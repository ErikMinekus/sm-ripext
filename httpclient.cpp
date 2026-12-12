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

#include "httpclient.h"
#include "httprequestcontext.h"
#include "httpfilecontext.h"

HTTPClient::~HTTPClient()
{
	SecureClearHeaderMap(this->headers);
}

const std::string HTTPClient::BuildURL(std::string_view endpoint) const
{
	std::string url(this->baseURL);

	// Avoid duplicate slashes when baseURL ends with '/' or endpoint starts with '/',
	// and avoid appending a trailing slash when endpoint is empty
	if (!endpoint.empty())
	{
		bool baseEndsWithSlash = !url.empty() && url.back() == '/';
		bool endpointStartsWithSlash = endpoint.front() == '/';

		if (baseEndsWithSlash && endpointStartsWithSlash)
		{
			endpoint.remove_prefix(1);
			url.append(endpoint);
		}
		else if (!baseEndsWithSlash && !endpointStartsWithSlash)
		{
			url.push_back('/');
			url.append(endpoint);
		}
		else
		{
			url.append(endpoint);
		}
	}

	return url;
}

struct curl_slist *HTTPClient::BuildHeaders(const char *acceptTypes, const char *contentType)
{
	struct curl_slist *headers = nullptr;

	// Build headers with std::string instead of a fixed 8192-byte stack buffer so long tokens are never truncated
	std::string acceptHeader = std::string("Accept: ") + acceptTypes;
	headers = curl_slist_append(headers, acceptHeader.c_str());

	std::string contentTypeHeader = std::string("Content-Type: ") + contentType;
	headers = curl_slist_append(headers, contentTypeHeader.c_str());

	for (HTTPHeaderMap::iterator iter = this->headers.iter(); !iter.empty(); iter.next())
	{
		// Pre-reserve exact header line length to avoid intermediate std::string allocations
		std::string customHeader;
		customHeader.reserve(iter->key.length() + 2 + iter->value.length());
		customHeader.append(iter->key.c_str(), iter->key.length());
		customHeader.append(": ", 2);
		customHeader.append(iter->value);
		headers = curl_slist_append(headers, customHeader.c_str());
	}

	return headers;
}

void HTTPClient::Request(const char *method, const char *endpoint, json_t *data, IPluginFunction *callback, cell_t value)
{
	IChangeableForward *forward = forwards->CreateForwardEx(nullptr, ET_Ignore, 3, nullptr, Param_Cell, Param_Cell, Param_String);
	if (forward == nullptr)
	{
		smutils->LogError(myself, "Could not create forward.");
		return;
	}

	if (!forward->AddFunction(callback))
	{
		// Release the allocated forward when binding the callback fails so it does not leak
		forwards->ReleaseForward(forward);
		smutils->LogError(myself, "Could not add callback function to forward.");
		return;
	}

	// Pass std::string_view directly to BuildURL without allocating a temporary std::string
	const std::string url = this->BuildURL(endpoint);
	struct curl_slist *headers = this->BuildHeaders("application/json", "application/json");
	HTTPRequestContext *context = new HTTPRequestContext(std::string(method), url, data, headers, forward, value,
		this->connectTimeout, this->followLocation ? 5 : 0, this->timeout, this->maxSendSpeed, this->maxRecvSpeed, false, "", "");

	g_RipExt.AddRequestToQueue(context);
}

void HTTPClient::DownloadFile(const char *endpoint, const char *path, IPluginFunction *callback, cell_t value)
{
	IChangeableForward *forward = forwards->CreateForwardEx(nullptr, ET_Ignore, 3, nullptr, Param_Cell, Param_Cell, Param_String);
	if (forward == nullptr)
	{
		smutils->LogError(myself, "Could not create forward.");
		return;
	}

	if (!forward->AddFunction(callback))
	{
		// Release the allocated forward when binding the callback fails so it does not leak
		forwards->ReleaseForward(forward);
		smutils->LogError(myself, "Could not add callback function to forward.");
		return;
	}

	// Pass std::string_view directly to BuildURL without allocating a temporary std::string
	const std::string url = this->BuildURL(endpoint);
	struct curl_slist *headers = this->BuildHeaders("*/*", "application/octet-stream");
	HTTPFileContext *context = new HTTPFileContext(false, url, std::string(path), headers, forward, value,
		this->connectTimeout, this->followLocation ? 5 : 0, this->timeout, this->maxSendSpeed, this->maxRecvSpeed, false, "", "");

	g_RipExt.AddRequestToQueue(context);
}

void HTTPClient::UploadFile(const char *endpoint, const char *path, IPluginFunction *callback, cell_t value)
{
	IChangeableForward *forward = forwards->CreateForwardEx(nullptr, ET_Ignore, 3, nullptr, Param_Cell, Param_Cell, Param_String);
	if (forward == nullptr)
	{
		smutils->LogError(myself, "Could not create forward.");
		return;
	}

	if (!forward->AddFunction(callback))
	{
		// Release the allocated forward when binding the callback fails so it does not leak
		forwards->ReleaseForward(forward);
		smutils->LogError(myself, "Could not add callback function to forward.");
		return;
	}

	// Pass std::string_view directly to BuildURL without allocating a temporary std::string
	const std::string url = this->BuildURL(endpoint);
	struct curl_slist *headers = this->BuildHeaders("*/*", "application/octet-stream");
	HTTPFileContext *context = new HTTPFileContext(true, url, std::string(path), headers, forward, value,
		this->connectTimeout, this->followLocation ? 5 : 0, this->timeout, this->maxSendSpeed, this->maxRecvSpeed, false, "", "");

	g_RipExt.AddRequestToQueue(context);
}

void HTTPClient::SetHeader(const char *name, const char *value)
{
	HTTPHeaderMap::Result existing = this->headers.find(name);
	if (existing.found())
	{
		SecureClearString(existing->value);
	}

	std::string vstr(value);
	this->headers.replace(name, std::move(vstr));
}

int HTTPClient::GetConnectTimeout() const
{
	return this->connectTimeout;
}

void HTTPClient::SetConnectTimeout(int connectTimeout)
{
	this->connectTimeout = connectTimeout;
}

bool HTTPClient::GetFollowLocation() const
{
	return this->followLocation;
}

void HTTPClient::SetFollowLocation(bool followLocation)
{
	this->followLocation = followLocation;
}

int HTTPClient::GetTimeout() const
{
	return this->timeout;
}

void HTTPClient::SetTimeout(int timeout)
{
	this->timeout = timeout;
}

int HTTPClient::GetMaxSendSpeed() const
{
	return this->maxSendSpeed;
}

void HTTPClient::SetMaxSendSpeed(int speed)
{
	this->maxSendSpeed = speed;
}

int HTTPClient::GetMaxRecvSpeed() const
{
	return this->maxRecvSpeed;
}

void HTTPClient::SetMaxRecvSpeed(int speed)
{
	this->maxRecvSpeed = speed;
}
