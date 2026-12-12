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

#include "httprequestcontext.h"

static size_t ReadRequestBody(void *body, size_t size, size_t nmemb, void *userdata)
{
	size_t total = size * nmemb;
	auto *context = static_cast<HTTPRequestContext *>(userdata);
	size_t to_copy = (context->size - context->pos < total) ? context->size - context->pos : total;

	memcpy(body, &(context->body[context->pos]), to_copy);
	context->pos += to_copy;

	return to_copy;
}

static size_t WriteResponseBody(char *body, size_t size, size_t nmemb, void *userdata)
{
	size_t total = size * nmemb;
	auto *response = static_cast<HTTPResponse *>(userdata);

	// Guard against integer overflow or responses exceeding MAX_RESPONSE_BODY_SIZE (16 MiB)
	if (total > MAX_RESPONSE_BODY_SIZE || response->size > MAX_RESPONSE_BODY_SIZE - total)
	{
		return 0;
	}

	size_t required = response->size + total + 1;
	if (required > response->capacity)
	{
		// Grow buffer geometrically (2x) to avoid O(N^2) realloc/memcpy overhead on large responses
		size_t newCapacity = response->capacity > 0 ? response->capacity * 2 : 4096;
		if (newCapacity < required)
		{
			newCapacity = required;
		}
		if (newCapacity > MAX_RESPONSE_BODY_SIZE + 1)
		{
			newCapacity = MAX_RESPONSE_BODY_SIZE + 1;
		}

		char *temp = static_cast<char *>(realloc(response->body, newCapacity));
		if (temp == nullptr)
		{
			return 0;
		}

		response->body = temp;
		response->capacity = newCapacity;
	}

	memcpy(&(response->body[response->size]), body, total);
	response->size += total;
	response->body[response->size] = '\0';

	return total;
}

static size_t ReceiveResponseHeader(char *buffer, size_t size, size_t nmemb, void *userdata)
{
	size_t total = size * nmemb;
	// Use C++ static_cast and drop redundant C 'struct' tag
	auto *response = static_cast<HTTPResponse *>(userdata);

	// Use std::string_view to slice the header line and field components without temporary allocations
	std::string_view line(buffer, total);

	// Strip trailing CR and LF characters safely
	while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
	{
		line.remove_suffix(1);
	}

	// Ignore empty lines (such as the blank separator line between headers and body)
	if (line.empty())
	{
		return total;
	}

	// Find the colon delimiter separating the header field name and value
	size_t colon = line.find(':');
	if (colon == std::string_view::npos)
	{
		return total;
	}

	// Lowercase the header name for case-insensitive lookup in HTTPHeaderMap
	std::string name(line.substr(0, colon));
	for (char &ch : name)
	{
		ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
	}

	// Skip optional leading whitespace (OWS: SP / HTAB) after the colon per RFC 9110
	std::string_view valueView = line.substr(colon + 1);
	size_t valueStart = valueView.find_first_not_of(" \t");
	std::string value = (valueStart == std::string_view::npos)
		? std::string()
		: std::string(valueView.substr(valueStart));

	response->headers.replace(name.c_str(), std::move(value));

	return total;
}

// Construct member std::strings directly from std::string_view arguments
HTTPRequestContext::HTTPRequestContext(std::string_view method, std::string_view url, json_t *data,
	struct curl_slist *headers, IChangeableForward *forward, cell_t value,
	long connectTimeout, long maxRedirects, long timeout, curl_off_t maxSendSpeed, curl_off_t maxRecvSpeed,
	bool useBasicAuth, std::string_view username, std::string_view password)
	: method(method), url(url), headers(headers), forward(forward), value(value),
	connectTimeout(connectTimeout), maxRedirects(maxRedirects), timeout(timeout),
	maxSendSpeed(maxSendSpeed), maxRecvSpeed(maxRecvSpeed), useBasicAuth(useBasicAuth),
	username(username), password(password)
{
	if (data != nullptr)
	{
		body = json_dumps(data, JSON_COMPACT);
		size = body ? strlen(body) : 0;
	}
}

HTTPRequestContext::~HTTPRequestContext()
{
	forwards->ReleaseForward(forward);

	// Guard curl_easy_cleanup in case this context is destroyed prior to InitCurl()
	if (curl != nullptr)
	{
		curl_easy_cleanup(curl);
		curl = nullptr;
	}

	SecureFreeHeaders(headers);
	// Zero-wipe serialized JSON payloads (which may contain API keys or tokens) before freeing
	SecureClearBuffer(body, size);
	free(body);
	free(response.body);
	SecureClearString(username);
	SecureClearString(password);
}

bool HTTPRequestContext::InitCurl()
{
	curl = curl_easy_init();
	if (curl == nullptr)
	{
		smutils->LogError(myself, "Could not initialize cURL session.");
		return false;
	}

	if (method.compare("POST") == 0)
	{
		// Pass pre-serialized body directly via CURLOPT_POSTFIELDS to avoid read-callback overhead
		curl_easy_setopt(curl, CURLOPT_POST, 1L);
		curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body != nullptr ? body : "");
		curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(size));
	}
	else if (method.compare("PUT") == 0)
	{
		curl_easy_setopt(curl, CURLOPT_UPLOAD, 1L);
		curl_easy_setopt(curl, CURLOPT_INFILESIZE_LARGE, static_cast<curl_off_t>(size));
		curl_easy_setopt(curl, CURLOPT_READDATA, this);
		curl_easy_setopt(curl, CURLOPT_READFUNCTION, &ReadRequestBody);
	}
	else if (method.compare("PATCH") == 0)
	{
		// Pass pre-serialized body directly via CURLOPT_POSTFIELDS for PATCH requests as well
		curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());
		curl_easy_setopt(curl, CURLOPT_POST, 1L);
		curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body != nullptr ? body : "");
		curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(size));
	}
	else if (method.compare("DELETE") == 0)
	{
		curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());
	}

	if (g_CurlShare != nullptr)
	{
		curl_easy_setopt(curl, CURLOPT_SHARE, g_CurlShare);
	}
	// Cache DNS entries for 5 minutes and shuffle multi-A/AAAA records across CDN endpoints
	curl_easy_setopt(curl, CURLOPT_DNS_CACHE_TIMEOUT, 300L);
	curl_easy_setopt(curl, CURLOPT_DNS_SHUFFLE_ADDRESSES, 1L);

	// Restrict initial and redirected protocols strictly to HTTP/HTTPS to prevent protocol smuggling
#if LIBCURL_VERSION_NUM >= 0x075500
	curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
	curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
#else
	curl_easy_setopt(curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
	curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
#endif

	// Explicitly enforce TLS peer/hostname verification and best-effort certificate revocation checking
	curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
	curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
#ifdef CURLSSLOPT_REVOKE_BEST_EFFORT
	curl_easy_setopt(curl, CURLOPT_SSL_OPTIONS, CURLSSLOPT_REVOKE_BEST_EFFORT);
#endif

	if (g_RipExt.hasCaBundle)
	{
		curl_easy_setopt(curl, CURLOPT_CAINFO, g_RipExt.caBundlePath);
	}

	curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
	// Use a 64 KiB receive buffer to reduce write-callback frequency on larger responses
	curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, 65536L);
	curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, connectTimeout);
	curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, error);
	curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
	curl_easy_setopt(curl, CURLOPT_HEADERDATA, &response);
	curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, &ReceiveResponseHeader);
	curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
	curl_easy_setopt(curl, CURLOPT_MAXREDIRS, maxRedirects);
	curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(curl, CURLOPT_PIPEWAIT, 1L);
	// Enable TCP keep-alive probes so NAT/firewall-dropped pooled connections are detected promptly
	curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
	curl_easy_setopt(curl, CURLOPT_TCP_KEEPIDLE, 30L);
	curl_easy_setopt(curl, CURLOPT_TCP_KEEPINTVL, 15L);
	curl_easy_setopt(curl, CURLOPT_PRIVATE, this);
	curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout);
	curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
	curl_easy_setopt(curl, CURLOPT_USERAGENT, SM_RIPEXT_USER_AGENT);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, &WriteResponseBody);

	if (maxRecvSpeed > 0)
	{
		curl_easy_setopt(curl, CURLOPT_MAX_RECV_SPEED_LARGE, maxRecvSpeed);
	}
	if (maxSendSpeed > 0)
	{
		curl_easy_setopt(curl, CURLOPT_MAX_SEND_SPEED_LARGE, maxSendSpeed);
	}
	if (useBasicAuth)
	{
		// Never forward Basic Auth credentials to different hosts on HTTP redirects
		curl_easy_setopt(curl, CURLOPT_UNRESTRICTED_AUTH, 0L);
		curl_easy_setopt(curl, CURLOPT_USERNAME, username.c_str());
		curl_easy_setopt(curl, CURLOPT_PASSWORD, password.c_str());
	}

#ifdef DEBUG
	curl_easy_setopt(curl, CURLOPT_VERBOSE, 1L);
#endif

	return true;
}

void HTTPRequestContext::OnCompleted()
{
	/* Return early if the plugin was unloaded while the thread was running */
	if (forward->GetFunctionCount() == 0)
	{
		return;
	}

	curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &response.status);

	HandleError err;
	HandleSecurity sec(nullptr, myself->GetIdentity());
	Handle_t hndlResponse = handlesys->CreateHandleEx(htHTTPResponse, &response, &sec, nullptr, &err);
	if (hndlResponse == BAD_HANDLE)
	{
		smutils->LogError(myself, "Could not create HTTP response handle (error %d)", err);
		return;
	}

	forward->PushCell(hndlResponse);
	forward->PushCell(value);
	forward->PushString(error);
	forward->Execute(nullptr);

	handlesys->FreeHandle(hndlResponse, &sec);
	handlesys->FreeHandle(response.hndlData, &sec);
}
