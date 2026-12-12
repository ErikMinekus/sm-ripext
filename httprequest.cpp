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

#include "httprequest.h"
#include "httprequestcontext.h"
#include "httpfilecontext.h"
#include "httpformcontext.h"

// Construct member std::string directly from std::string_view
HTTPRequest::HTTPRequest(std::string_view url) : url(url)
{
}

HTTPRequest::~HTTPRequest()
{
	SecureClearString(username);
	SecureClearString(password);
	SecureClearString(formData);
	SecureClearString(query);
	SecureClearHeaderMap(headers);
}

void HTTPRequest::Perform(const char *method, json_t *data, IChangeableForward *forward, cell_t value)
{
	HTTPRequestContext *context = new HTTPRequestContext(method, BuildURL(), data, BuildHeaders(), forward, value,
		connectTimeout, maxRedirects, timeout, maxSendSpeed, maxRecvSpeed, useBasicAuth, username, password);

	g_RipExt.AddRequestToQueue(context);
}

void HTTPRequest::DownloadFile(const char *path, IChangeableForward *forward, cell_t value)
{
	SetHeader("Accept", "*/*");
	SetHeader("Content-Type", "application/octet-stream");

	HTTPFileContext *context = new HTTPFileContext(false, BuildURL(), path, BuildHeaders(), forward, value,
		connectTimeout, maxRedirects, timeout, maxSendSpeed, maxRecvSpeed, useBasicAuth, username, password);

	g_RipExt.AddRequestToQueue(context);
}

void HTTPRequest::UploadFile(const char *path, IChangeableForward *forward, cell_t value)
{
	SetHeader("Accept", "*/*");
	SetHeader("Content-Type", "application/octet-stream");

	HTTPFileContext *context = new HTTPFileContext(true, BuildURL(), path, BuildHeaders(), forward, value,
		connectTimeout, maxRedirects, timeout, maxSendSpeed, maxRecvSpeed, useBasicAuth, username, password);

	g_RipExt.AddRequestToQueue(context);
}

void HTTPRequest::PostForm(IChangeableForward *forward, cell_t value)
{
	SetHeader("Accept", "application/json");
	SetHeader("Content-Type", "application/x-www-form-urlencoded");

	HTTPFormContext *context = new HTTPFormContext(BuildURL(), formData, BuildHeaders(), forward, value,
		connectTimeout, maxRedirects, timeout, maxSendSpeed, maxRecvSpeed, useBasicAuth, username, password);

	g_RipExt.AddRequestToQueue(context);
}

const std::string HTTPRequest::BuildURL() const
{
	std::string url(this->url);

	// If the base URL already contains a query string ('?'), replace the leading '?' in query with '&'
	if (!query.empty())
	{
		std::string_view queryView(query);
		if (url.find('?') != std::string::npos)
		{
			queryView.remove_prefix(1);
			url.push_back('&');
		}
		url.append(queryView);
	}

	return url;
}

void HTTPRequest::AppendQueryParam(const char *name, const char *value)
{
	if (name == nullptr || value == nullptr)
	{
		return;
	}

	// curl_easy_escape accepts nullptr for the CURL* handle, avoiding full session allocation per parameter
	char *escapedName = curl_easy_escape(nullptr, name, 0);
	char *escapedValue = curl_easy_escape(nullptr, value, 0);

	if (escapedName != nullptr && escapedValue != nullptr)
	{
		query.append(query.empty() ? "?" : "&");
		query.append(escapedName);
		query.append("=");
		query.append(escapedValue);
	}

	curl_free(escapedName);
	curl_free(escapedValue);
}

void HTTPRequest::AppendFormParam(const char *name, const char *value)
{
	if (name == nullptr || value == nullptr)
	{
		return;
	}

	// curl_easy_escape accepts nullptr for the CURL* handle, avoiding full session allocation per parameter
	char *escapedName = curl_easy_escape(nullptr, name, 0);
	char *escapedValue = curl_easy_escape(nullptr, value, 0);

	if (escapedName != nullptr && escapedValue != nullptr)
	{
		formData.append(formData.empty() ? "" : "&");
		formData.append(escapedName);
		formData.append("=");
		formData.append(escapedValue);
	}

	curl_free(escapedName);
	curl_free(escapedValue);
}

struct curl_slist *HTTPRequest::BuildHeaders()
{
	struct curl_slist *headers = nullptr;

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

void HTTPRequest::SetHeader(const char *name, const char *value)
{
	HTTPHeaderMap::Result existing = headers.find(name);
	if (existing.found())
	{
		SecureClearString(existing->value);
	}

	std::string vstr(value);
	headers.replace(name, std::move(vstr));
}

bool HTTPRequest::UseBasicAuth() const
{
	return useBasicAuth;
}

const std::string &HTTPRequest::GetUsername() const
{
	return username;
}

const std::string &HTTPRequest::GetPassword() const
{
	return password;
}

void HTTPRequest::SetBasicAuth(const char *username, const char *password)
{
	SecureClearString(this->username);
	SecureClearString(this->password);
	this->useBasicAuth = true;
	this->username = username;
	this->password = password;
}

int HTTPRequest::GetConnectTimeout() const
{
	return connectTimeout;
}

void HTTPRequest::SetConnectTimeout(int connectTimeout)
{
	this->connectTimeout = connectTimeout;
}

int HTTPRequest::GetMaxRedirects() const
{
	return maxRedirects;
}

void HTTPRequest::SetMaxRedirects(int maxRedirects)
{
	this->maxRedirects = maxRedirects;
}

int HTTPRequest::GetMaxRecvSpeed() const
{
	return maxRecvSpeed;
}

void HTTPRequest::SetMaxRecvSpeed(int maxSpeed)
{
	this->maxRecvSpeed = maxSpeed;
}

int HTTPRequest::GetMaxSendSpeed() const
{
	return maxSendSpeed;
}

void HTTPRequest::SetMaxSendSpeed(int maxSpeed)
{
	this->maxSendSpeed = maxSpeed;
}

int HTTPRequest::GetTimeout() const
{
	return timeout;
}

void HTTPRequest::SetTimeout(int timeout)
{
	this->timeout = timeout;
}