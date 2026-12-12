/**
 * vim: set ts=4 :
 * =============================================================================
 * SourceMod REST in Pawn Extension
 * Copyright 2017-2025 Erik Minekus
 * =============================================================================
 *
 * This program is free software: you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free Software
 * Foundation, either version 3 of the License, or (at your option) any later
 * version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
 * FOR A PARTICULAR PURPOSE.  See the GNU General Public License for more
 * details.
 *
 * You should have received a copy of the GNU General Public License along with
 * this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "extension.h"
#include "httpclient.h"
#include "httprequest.h"
#include "queue.h"
#include <atomic>
#include <mutex>

// Limit the max processing request per tick
constexpr int MAX_PROCESS = 10;

RipExt g_RipExt;		/**< Global singleton for extension's main interface */

SMEXT_LINK(&g_RipExt);

LockedQueue<IHTTPContext *> g_RequestQueue;
LockedQueue<IHTTPContext *> g_CompletedRequestQueue;

// Track queue sizes atomically so FrameHook() avoids acquiring mutexes on idle server ticks
std::atomic<size_t> g_PendingRequestCount{0};
std::atomic<size_t> g_CompletedRequestCount{0};
// Coalesce uv_async_send() wakeups so we only issue one kernel wakeup per pending batch
std::atomic<bool> g_PerformScheduled{false};

CURLM *g_Curl = nullptr;
CURLSH *g_CurlShare = nullptr;
uv_loop_t *g_Loop;
uv_thread_t g_Thread;
uv_timer_t g_Timeout;

uv_async_t g_AsyncPerformRequests;
uv_async_t g_AsyncStopLoop;

HTTPClientHandler	g_HTTPClientHandler;
HandleType_t		htHTTPClient;

HTTPRequestHandler	g_HTTPRequestHandler;
HandleType_t		htHTTPRequest;

HTTPResponseHandler	g_HTTPResponseHandler;
HandleType_t			htHTTPResponse;

JSONHandler		g_JSONHandler;
HandleType_t		htJSON;

JSONObjectKeysHandler	g_JSONObjectKeysHandler;
HandleType_t			htJSONObjectKeys;

static void CheckCompletedRequests()
{
	CURLMsg *message;
	int pending;

	while ((message = curl_multi_info_read(g_Curl, &pending)))
	{
		if (message->msg != CURLMSG_DONE)
		{
			continue;
		}

		CURL *curl = message->easy_handle;
		curl_multi_remove_handle(g_Curl, curl);

		IHTTPContext *context = nullptr;
		curl_easy_getinfo(curl, CURLINFO_PRIVATE, &context);

		// Use C++17 std::scoped_lock for RAII mutex management and publish count atomically
		{
			std::scoped_lock lock(g_CompletedRequestQueue);
			g_CompletedRequestQueue.Push(context);
			g_CompletedRequestCount.fetch_add(1, std::memory_order_release);
		}
	}
}

// Suppress unused parameter warnings on libuv, libcurl, and SourceMod callbacks
static void PerformRequests(uv_timer_t * /*handle*/)
{
	int running;
	curl_multi_socket_action(g_Curl, CURL_SOCKET_TIMEOUT, 0, &running);

	CheckCompletedRequests();
}

static void CurlSocketActivity(uv_poll_t *handle, int /*status*/, int events)
{
	auto *context = static_cast<CurlContext *>(handle->data);
	int flags = 0;

	if (events & UV_READABLE)
	{
		flags |= CURL_CSELECT_IN;
	}
	if (events & UV_WRITABLE)
	{
		flags |= CURL_CSELECT_OUT;
	}

	int running;
	curl_multi_socket_action(g_Curl, context->socket, flags, &running);

	CheckCompletedRequests();
}

static int CurlSocketCallback(CURL * /*curl*/, curl_socket_t socket, int action, void * /*userdata*/, void *socketdata)
{
	CurlContext *context;
	int events = 0;

	switch (action)
	{
		case CURL_POLL_IN:
		case CURL_POLL_OUT:
		case CURL_POLL_INOUT:
			context = socketdata ? static_cast<CurlContext *>(socketdata) : new CurlContext(socket);
			if (!context->initialized)
			{
				context->Destroy();
				return -1;
			}
			curl_multi_assign(g_Curl, socket, context);

			if (action != CURL_POLL_IN)
			{
				events |= UV_WRITABLE;
			}
			if (action != CURL_POLL_OUT)
			{
				events |= UV_READABLE;
			}

			uv_poll_start(&context->poll_handle, events, &CurlSocketActivity);
			break;
		case CURL_POLL_REMOVE:
			if (socketdata)
			{
				context = static_cast<CurlContext *>(socketdata);
				context->Destroy();

				curl_multi_assign(g_Curl, socket, nullptr);
			}
			break;
	}

	return 0;
}

static int CurlTimeoutCallback(CURLM * /*multi*/, long timeout_ms, void * /*userdata*/)
{
	if (timeout_ms == -1)
	{
		uv_timer_stop(&g_Timeout);
		return 0;
	}

	uv_timer_start(&g_Timeout, &PerformRequests, timeout_ms, 0);
	return 0;
}

static void EventLoop(void * /*data*/)
{
	uv_run(g_Loop, UV_RUN_DEFAULT);
}

static void AsyncPerformRequests([[maybe_unused]] uv_async_t *handle)
{
	// Clear scheduled flag before draining so any concurrent enqueue re-triggers a wakeup
	g_PerformScheduled.store(false, std::memory_order_release);

	std::scoped_lock lock(g_RequestQueue);
	while (!g_RequestQueue.Empty())
	{
		IHTTPContext *context = g_RequestQueue.Pop();
		g_PendingRequestCount.fetch_sub(1, std::memory_order_relaxed);
		if (context->InitCurl())
		{
			curl_multi_add_handle(g_Curl, context->curl);
		}
		else
		{
			delete context;
		}
	}
}

static void AsyncStopLoop(uv_async_t * /*handle*/)
{
	// Stop the timeout timer and close all persistent libuv handles so uv_run() can exit cleanly
	// once all close callbacks have completed (preventing UV_EBUSY in uv_loop_close)
	uv_timer_stop(&g_Timeout);
	uv_close(reinterpret_cast<uv_handle_t *>(&g_Timeout), nullptr);
	uv_close(reinterpret_cast<uv_handle_t *>(&g_AsyncPerformRequests), nullptr);
	uv_close(reinterpret_cast<uv_handle_t *>(&g_AsyncStopLoop), nullptr);
}

static void FrameHook([[maybe_unused]] bool simulating)
{
	// Coalesce worker wakeups: only call uv_async_send() once per batch of queued requests
	if (g_PendingRequestCount.load(std::memory_order_acquire) > 0 &&
		!g_PerformScheduled.exchange(true, std::memory_order_acq_rel))
	{
		uv_async_send(&g_AsyncPerformRequests);
	}

	if (g_CompletedRequestCount.load(std::memory_order_acquire) == 0)
	{
		return;
	}

	// Drain up to MAX_PROCESS completed requests per game tick, releasing the lock before plugin callbacks
	int count = 0;
	while (count < MAX_PROCESS)
	{
		IHTTPContext *context = nullptr;
		{
			std::scoped_lock lock(g_CompletedRequestQueue);
			if (g_CompletedRequestQueue.Empty())
			{
				break;
			}
			context = g_CompletedRequestQueue.Pop();
			g_CompletedRequestCount.fetch_sub(1, std::memory_order_relaxed);
		}

		// Execute plugin callback and free context outside the lock so the libuv thread is never blocked
		context->OnCompleted();
		delete context;
		count++;
	}
}

bool RipExt::SDK_OnLoad(char *error, size_t maxlength, [[maybe_unused]] bool late)
{
	sharesys->AddNatives(myself, http_natives);
	sharesys->AddNatives(myself, json_natives);
	sharesys->RegisterLibrary(myself, "ripext");

	/* Initialize cURL */
	CURLcode res = curl_global_init(CURL_GLOBAL_ALL);
	if (res != CURLE_OK)
	{
		smutils->Format(error, maxlength, "%s", curl_easy_strerror(res));
		return false;
	}

	g_Curl = curl_multi_init();
	if (g_Curl == nullptr)
	{
		curl_global_cleanup();
		smutils->Format(error, maxlength, "Could not initialize cURL multi handle.");
		return false;
	}
	curl_multi_setopt(g_Curl, CURLMOPT_SOCKETFUNCTION, &CurlSocketCallback);
	curl_multi_setopt(g_Curl, CURLMOPT_TIMERFUNCTION, &CurlTimeoutCallback);
	// Bound the libcurl multi connection cache and per-host concurrency to prevent socket exhaustion
	curl_multi_setopt(g_Curl, CURLMOPT_MAXCONNECTS, 32L);
	curl_multi_setopt(g_Curl, CURLMOPT_MAX_HOST_CONNECTIONS, 8L);

	// Share DNS cache and TLS session tickets across all easy handles on the worker thread
	g_CurlShare = curl_share_init();
	if (g_CurlShare != nullptr)
	{
		curl_share_setopt(g_CurlShare, CURLSHOPT_SHARE, CURL_LOCK_DATA_DNS);
		curl_share_setopt(g_CurlShare, CURLSHOPT_SHARE, CURL_LOCK_DATA_SSL_SESSION);
	}

	/* Initialize libuv */
	g_Loop = uv_default_loop();
	if (g_Loop == nullptr)
	{
		curl_multi_cleanup(g_Curl);
		g_Curl = nullptr;
		if (g_CurlShare != nullptr)
		{
			curl_share_cleanup(g_CurlShare);
			g_CurlShare = nullptr;
		}
		curl_global_cleanup();
		smutils->Format(error, maxlength, "Could not initialize libuv event loop.");
		return false;
	}

	uv_timer_init(g_Loop, &g_Timeout);
	uv_async_init(g_Loop, &g_AsyncPerformRequests, &AsyncPerformRequests);
	uv_async_init(g_Loop, &g_AsyncStopLoop, &AsyncStopLoop);
	uv_thread_create(&g_Thread, &EventLoop, nullptr);

	/* Set up access rights for the 'HTTPRequest' handle type */
	HandleAccess haHTTPRequest;
	handlesys->InitAccessDefaults(nullptr, &haHTTPRequest);
	haHTTPRequest.access[HandleAccess_Delete] = 0;

	/* Set up access rights for the 'HTTPResponse' handle type */
	HandleAccess haHTTPResponse;
	handlesys->InitAccessDefaults(nullptr, &haHTTPResponse);
	haHTTPResponse.access[HandleAccess_Clone] = HANDLE_RESTRICT_IDENTITY;

	/* Set up access rights for the 'JSON' handle type */
	HandleAccess haJSON;
	handlesys->InitAccessDefaults(nullptr, &haJSON);
	haJSON.access[HandleAccess_Delete] = 0;

	htHTTPClient = handlesys->CreateType("HTTPClient", &g_HTTPClientHandler, 0, nullptr, nullptr, myself->GetIdentity(), nullptr);
	htHTTPRequest = handlesys->CreateType("HTTPRequest", &g_HTTPRequestHandler, 0, nullptr, &haHTTPRequest, myself->GetIdentity(), nullptr);
	htHTTPResponse = handlesys->CreateType("HTTPResponse", &g_HTTPResponseHandler, 0, nullptr, &haHTTPResponse, myself->GetIdentity(), nullptr);
	htJSON = handlesys->CreateType("JSON", &g_JSONHandler, 0, nullptr, &haJSON, myself->GetIdentity(), nullptr);
	htJSONObjectKeys = handlesys->CreateType("JSONObjectKeys", &g_JSONObjectKeysHandler, 0, nullptr, nullptr, myself->GetIdentity(), nullptr);

	smutils->AddGameFrameHook(&FrameHook);
	smutils->BuildPath(Path_SM, caBundlePath, sizeof(caBundlePath), SM_RIPEXT_CA_BUNDLE_PATH);

	// Only pass CURLOPT_CAINFO when the bundled CA file exists; otherwise fall back to OS CA store
	struct stat caStat;
	hasCaBundle = (stat(caBundlePath, &caStat) == 0);

	return true;
}

void RipExt::SDK_OnUnload()
{
	// Remove the game frame hook first so no new async signals or completion callbacks run during shutdown
	smutils->RemoveGameFrameHook(&FrameHook);

	// Signal the libuv worker thread to close all handles and exit uv_run() naturally
	if (g_Loop != nullptr)
	{
		uv_async_send(&g_AsyncStopLoop);
		uv_thread_join(&g_Thread);
		uv_loop_close(g_Loop);
		g_Loop = nullptr;
	}

	// Clean up libcurl multi handle and global state
	if (g_Curl != nullptr)
	{
		curl_multi_cleanup(g_Curl);
		if (g_CurlShare != nullptr)
		{
			curl_share_cleanup(g_CurlShare);
			g_CurlShare = nullptr;
		}

		g_Curl = nullptr;
	}
	curl_global_cleanup();

	// Drain and free any unstarted requests remaining in g_RequestQueue under a scoped lock
	{
		std::scoped_lock lock(g_RequestQueue);
		while (!g_RequestQueue.Empty())
		{
			delete g_RequestQueue.Pop();
		}
		g_PendingRequestCount.store(0, std::memory_order_relaxed);
	}

	// Drain and free any finished requests that were not yet delivered to plugins under a scoped lock
	{
		std::scoped_lock lock(g_CompletedRequestQueue);
		while (!g_CompletedRequestQueue.Empty())
		{
			delete g_CompletedRequestQueue.Pop();
		}
		g_CompletedRequestCount.store(0, std::memory_order_relaxed);
	}

	// Unregister all extension Handle types
	handlesys->RemoveType(htHTTPClient, myself->GetIdentity());
	handlesys->RemoveType(htHTTPRequest, myself->GetIdentity());
	handlesys->RemoveType(htHTTPResponse, myself->GetIdentity());
	handlesys->RemoveType(htJSON, myself->GetIdentity());
	handlesys->RemoveType(htJSONObjectKeys, myself->GetIdentity());
}

void RipExt::AddRequestToQueue(IHTTPContext *context)
{
	// Use C++17 std::scoped_lock for RAII mutex management and publish count atomically
	std::scoped_lock lock(g_RequestQueue);
	g_RequestQueue.Push(context);
	g_PendingRequestCount.fetch_add(1, std::memory_order_release);
}

// Suppress unused HandleType_t / object parameters in SourceMod handle destruction callbacks
void HTTPClientHandler::OnHandleDestroy([[maybe_unused]] HandleType_t type, void *object)
{
	delete static_cast<HTTPClient *>(object);
}

void HTTPRequestHandler::OnHandleDestroy([[maybe_unused]] HandleType_t type, void *object)
{
	delete static_cast<HTTPRequest *>(object);
}

void HTTPResponseHandler::OnHandleDestroy([[maybe_unused]] HandleType_t type, [[maybe_unused]] void *object)
{
	/* Response objects are automatically cleaned up */
}

void JSONHandler::OnHandleDestroy([[maybe_unused]] HandleType_t type, void *object)
{
	json_decref(static_cast<json_t *>(object));
}

void JSONObjectKeysHandler::OnHandleDestroy([[maybe_unused]] HandleType_t type, void *object)
{
	delete static_cast<JSONObjectKeys *>(object);
}


