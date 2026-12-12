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

#ifndef _INCLUDE_SOURCEMOD_EXTENSION_PROPER_H_
#define _INCLUDE_SOURCEMOD_EXTENSION_PROPER_H_

#include <string>
#include <curl/curl.h>
#include <jansson.h>
#include <sm_stringhashmap.h>
#include <stdlib.h>
#include <string.h>
#include <string_view>
#include <uv.h>
#include "smsdk_ext.h"
#include <filesystem>

// Use C++17 constexpr constants instead of preprocessor macros
constexpr char SM_RIPEXT_CA_BUNDLE_PATH[] = "configs/ripext/ca-bundle.crt";
constexpr char SM_RIPEXT_USER_AGENT[] = "sm-ripext/" SMEXT_CONF_VERSION;
// Cap in-memory HTTP responses at 16 MiB to prevent unbounded RAM usage (large payloads should use DownloadFile)
constexpr size_t MAX_RESPONSE_BODY_SIZE = 16 * 1024 * 1024;

extern uv_loop_t *g_Loop;
extern CURLSH *g_CurlShare;

using HTTPHeaderMap = StringHashMap<std::string>;

// Zero-wipe sensitive credential strings using volatile writes so the compiler cannot optimize the wipe away
inline void SecureClearString(std::string &str)
{
	if (!str.empty())
	{
		volatile char *ptr = &str[0];
		for (size_t i = 0; i < str.size(); ++i)
		{
			ptr[i] = '\0';
		}
		str.clear();
	}
}

// Zero-wipe raw heap buffers using volatile writes before calling free()
inline void SecureClearBuffer(void *ptr, size_t len)
{
	if (ptr != nullptr && len > 0)
	{
		volatile char *bytes = static_cast<volatile char *>(ptr);
		for (size_t i = 0; i < len; ++i)
		{
			bytes[i] = '\0';
		}
	}
}

// Zero-wipe all stored header values in an HTTPHeaderMap before destruction
inline void SecureClearHeaderMap(HTTPHeaderMap &headers)
{
	for (HTTPHeaderMap::iterator iter = headers.iter(); !iter.empty(); iter.next())
	{
		SecureClearString(iter->value);
	}
	headers.clear();
}

// Zero-wipe every string node in a libcurl header slist before freeing it
inline void SecureFreeHeaders(struct curl_slist *headers)
{
	for (struct curl_slist *node = headers; node != nullptr; node = node->next)
	{
		if (node->data != nullptr)
		{
			SecureClearBuffer(node->data, strlen(node->data));
		}
	}
	curl_slist_free_all(headers);
}

// Reject empty paths, leading separators, colons/NTFS streams, trailing dots/spaces, and '..' traversal segments
inline bool IsUnsafeGamePath(std::string_view path)
{
	if (path.empty())
	{
		return true;
	}

	// Reject leading path separators or any colon (Windows drive letters and NTFS Alternate Data Streams)
	if (path.front() == '/' || path.front() == '\\' || path.find(':') != std::string_view::npos)
	{
		return true;
	}

	size_t pos = 0;
	while (pos <= path.size())
	{
		size_t next = path.find_first_of("/\\", pos);
		std::string_view segment = (next == std::string_view::npos)
			? path.substr(pos)
			: path.substr(pos, next - pos);

		if (segment == "..")
		{
			return true;
		}

		// Reject trailing dots or spaces that Windows Win32 path normalization silently strips
		if (!segment.empty() && (segment.back() == '.' || segment.back() == ' '))
		{
			return true;
		}

		if (next == std::string_view::npos)
		{
			break;
		}
		pos = next + 1;
	}

	return false;
}

// Resolve a relative game path via weakly_canonical() and verify it stays strictly within the game root
// (blocking symlink escapes in addition to lexical '..' traversal)
inline bool ResolveSafeGamePath(std::string_view relativePath, char *outPath, size_t outSize)
{
	if (IsUnsafeGamePath(relativePath) || outPath == nullptr || outSize == 0)
	{
		return false;
	}

	char gameRootRaw[PLATFORM_MAX_PATH];
	smutils->BuildPath(Path_Game, gameRootRaw, sizeof(gameRootRaw), "");

	char candidateRaw[PLATFORM_MAX_PATH];
	smutils->BuildPath(Path_Game, candidateRaw, sizeof(candidateRaw), "%.*s",
		static_cast<int>(relativePath.size()), relativePath.data());

	std::error_code ec;
	std::filesystem::path canonicalRoot = std::filesystem::weakly_canonical(gameRootRaw, ec);
	if (ec)
	{
		return false;
	}
	canonicalRoot = canonicalRoot.lexically_normal();
	if (canonicalRoot.filename() == ".")
	{
		canonicalRoot = canonicalRoot.parent_path();
	}

	std::filesystem::path canonicalTarget = std::filesystem::weakly_canonical(candidateRaw, ec);
	if (ec)
	{
		return false;
	}
	canonicalTarget = canonicalTarget.lexically_normal();

	// Ensure canonicalTarget is strictly beneath canonicalRoot (matching at path-component boundaries)
	auto rootIt = canonicalRoot.begin();
	auto targetIt = canonicalTarget.begin();
	for (; rootIt != canonicalRoot.end(); ++rootIt, ++targetIt)
	{
		if (rootIt->empty())
		{
			continue;
		}
		if (targetIt == canonicalTarget.end() || *rootIt != *targetIt)
		{
			return false;
		}
	}

	// Reject paths that resolve to the game root directory itself
	if (targetIt == canonicalTarget.end() || targetIt->empty())
	{
		return false;
	}

	std::string resolvedStr = canonicalTarget.string();
	if (resolvedStr.size() >= outSize)
	{
		return false;
	}

	memcpy(outPath, resolvedStr.c_str(), resolvedStr.size() + 1);
	return true;
}

class IHTTPContext
{
public:
	virtual bool InitCurl() = 0;
	virtual void OnCompleted() = 0;
	virtual ~IHTTPContext() {}

	// Initialize to nullptr so destructors can safely clean up contexts deleted prior to InitCurl()
	CURL *curl = nullptr;
};


struct CurlContext {
	CurlContext(curl_socket_t socket) : socket(socket)
	{
		// Track whether uv_poll_init_socket succeeded so Destroy() never closes an uninitialized handle
		initialized = (uv_poll_init_socket(g_Loop, &poll_handle, socket) == 0);
		poll_handle.data = this;
	}

	void Destroy()
	{
		if (!initialized)
		{
			delete this;
			return;
		}

		uv_poll_stop(&poll_handle);
		uv_close(reinterpret_cast<uv_handle_t *>(&poll_handle), OnClosed);
	}

	static void OnClosed(uv_handle_t *handle)
	{
		delete static_cast<CurlContext *>(handle->data);
	}

	curl_socket_t socket;
	uv_poll_t poll_handle;
	bool initialized = false;
};

struct HTTPResponse {
	long status = 0;
	json_t *data = nullptr;
	Handle_t hndlData = BAD_HANDLE;
	HTTPHeaderMap headers;

	char *body = nullptr;
	size_t size = 0;
	size_t capacity = 0;
};

struct JSONObjectKeys {
	// Retain a reference to object so closing the parent JSONObject handle mid-iteration cannot cause a use-after-free
	JSONObjectKeys(json_t *object) : object(json_incref(object)), iter(json_object_iter(object)) {}

	~JSONObjectKeys()
	{
		json_decref(object);
	}

	const char *GetKey()
	{
		return json_object_iter_key(iter);
	}

	void Next()
	{
		// Guard against advancing a nullptr iterator at the end of the object
		if (iter != nullptr)
		{
			iter = json_object_iter_next(object, iter);
		}
	}

private:
	json_t *object;
	void *iter;
};

/**
 * @brief Implementation of the REST in Pawn Extension.
 * Note: Uncomment one of the pre-defined virtual functions in order to use it.
 */
class RipExt : public SDKExtension
{
public:
	/**
	 * @brief This is called after the initial loading sequence has been processed.
	 *
	 * @param error		Error message buffer.
	 * @param maxlength	Size of error message buffer.
	 * @param late		Whether or not the module was loaded after map load.
	 * @return			True to succeed loading, false to fail.
	 */
	virtual bool SDK_OnLoad(char *error, size_t maxlength, bool late);

	/**
	 * @brief This is called right before the extension is unloaded.
	 */
	virtual void SDK_OnUnload();

	/**
	 * @brief This is called once all known extensions have been loaded.
	 * Note: It is is a good idea to add natives here, if any are provided.
	 */
	//virtual void SDK_OnAllLoaded();

	/**
	 * @brief Called when the pause state is changed.
	 */
	//virtual void SDK_OnPauseChange(bool paused);

	/**
	 * @brief this is called when Core wants to know if your extension is working.
	 *
	 * @param error		Error message buffer.
	 * @param maxlength	Size of error message buffer.
	 * @return			True if working, false otherwise.
	 */
	//virtual bool QueryRunning(char *error, size_t maxlength);
public:
#if defined SMEXT_CONF_METAMOD
	/**
	 * @brief Called when Metamod is attached, before the extension version is called.
	 *
	 * @param error			Error buffer.
	 * @param maxlength		Maximum size of error buffer.
	 * @param late			Whether or not Metamod considers this a late load.
	 * @return				True to succeed, false to fail.
	 */
	//virtual bool SDK_OnMetamodLoad(ISmmAPI *ismm, char *error, size_t maxlength, bool late);

	/**
	 * @brief Called when Metamod is detaching, after the extension version is called.
	 * NOTE: By default this is blocked unless sent from SourceMod.
	 *
	 * @param error			Error buffer.
	 * @param maxlength		Maximum size of error buffer.
	 * @return				True to succeed, false to fail.
	 */
	//virtual bool SDK_OnMetamodUnload(char *error, size_t maxlength);

	/**
	 * @brief Called when Metamod's pause state is changing.
	 * NOTE: By default this is blocked unless sent from SourceMod.
	 *
	 * @param paused		Pause state being set.
	 * @param error			Error buffer.
	 * @param maxlength		Maximum size of error buffer.
	 * @return				True to succeed, false to fail.
	 */
	//virtual bool SDK_OnMetamodPauseChange(bool paused, char *error, size_t maxlength);
#endif
public:
	void AddRequestToQueue(IHTTPContext *context);

	char caBundlePath[PLATFORM_MAX_PATH];
	bool hasCaBundle = false;
};

class HTTPClientHandler : public IHandleTypeDispatch
{
public:
	void OnHandleDestroy(HandleType_t type, void *object);
};

class HTTPRequestHandler : public IHandleTypeDispatch
{
public:
	void OnHandleDestroy(HandleType_t type, void *object);
};

class HTTPResponseHandler : public IHandleTypeDispatch
{
public:
	void OnHandleDestroy(HandleType_t type, void *object);
};

class JSONHandler : public IHandleTypeDispatch
{
public:
	void OnHandleDestroy(HandleType_t type, void *object);
};

class JSONObjectKeysHandler : public IHandleTypeDispatch
{
public:
	void OnHandleDestroy(HandleType_t type, void *object);
};

extern RipExt g_RipExt;

extern HTTPClientHandler	g_HTTPClientHandler;
extern HandleType_t			htHTTPClient;

extern HTTPRequestHandler	g_HTTPRequestHandler;
extern HandleType_t			htHTTPRequest;

extern HTTPResponseHandler	g_HTTPResponseHandler;
extern HandleType_t				htHTTPResponse;

extern JSONHandler	g_JSONHandler;
extern HandleType_t		htJSON;

extern JSONObjectKeysHandler	g_JSONObjectKeysHandler;
extern HandleType_t				htJSONObjectKeys;

extern const sp_nativeinfo_t http_natives[];
extern const sp_nativeinfo_t json_natives[];

#endif // _INCLUDE_SOURCEMOD_EXTENSION_PROPER_H_
