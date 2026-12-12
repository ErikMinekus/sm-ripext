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

static HTTPRequest *GetRequestFromHandle(IPluginContext *pContext, Handle_t hndl)
{
	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	HTTPRequest *request;
	if ((err=handlesys->ReadHandle(hndl, htHTTPRequest, &sec, (void **)&request)) != HandleError_None)
	{
		pContext->ThrowNativeError("Invalid HTTPRequest handle %x (error %d)", hndl, err);
		return nullptr;
	}

	return request;
}

static json_t *GetJSONFromHandle(IPluginContext *pContext, Handle_t hndl)
{
	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	json_t *json;
	if ((err=handlesys->ReadHandle(hndl, htJSON, &sec, (void **)&json)) != HandleError_None)
	{
		pContext->ThrowNativeError("Invalid JSON handle %x (error %d)", hndl, err);
		return nullptr;
	}

	return json;
}

// Create a completion forward and safely release it if binding the callback fails
static IChangeableForward *CreateCompletionForward(IPluginContext *pContext, cell_t funcId)
{
	IPluginFunction *callback = pContext->GetFunctionById(funcId);
	IChangeableForward *forward = forwards->CreateForwardEx(nullptr, ET_Ignore, 3, nullptr, Param_Cell, Param_Cell, Param_String);
	if (forward == nullptr)
	{
		pContext->ThrowNativeError("Could not create forward.");
		return nullptr;
	}
	if (!forward->AddFunction(callback))
	{
		// Release the allocated forward so invalid callback IDs do not leak memory
		forwards->ReleaseForward(forward);
		pContext->ThrowNativeError("Could not add callback function to forward.");
		return nullptr;
	}

	return forward;
}

// Validate HTTP header field names per RFC 9110 (non-empty token without whitespace, colons, or control chars)
static bool IsValidHeaderName(const char *name)
{
	if (name == nullptr || name[0] == '\0')
	{
		return false;
	}

	for (const char *p = name; *p != '\0'; ++p)
	{
		unsigned char ch = static_cast<unsigned char>(*p);
		if (ch <= 0x20 || ch >= 0x7F || ch == ':')
		{
			return false;
		}
	}

	return true;
}

// Reject CR/LF control characters in header values to prevent HTTP header injection (CRLF smuggling)
static bool IsValidHeaderValue(const char *value)
{
	if (value == nullptr)
	{
		return false;
	}

	for (const char *p = value; *p != '\0'; ++p)
	{
		unsigned char ch = static_cast<unsigned char>(*p);
		if (ch == '\r' || ch == '\n' || (ch < 0x20 && ch != '\t') || ch == 0x7F)
		{
			return false;
		}
	}

	return true;
}

// Reject empty URLs or URLs containing ASCII control characters (CR, LF, TAB, NUL, etc.)
static bool IsValidURL(const char *url)
{
	if (url == nullptr || url[0] == '\0')
	{
		return false;
	}

	for (const char *p = url; *p != '\0'; ++p)
	{
		unsigned char ch = static_cast<unsigned char>(*p);
		if (ch <= 0x1F || ch == 0x7F)
		{
			return false;
		}
	}

	return true;
}

// Check whether a URL or relative endpoint contains ASCII control characters (0x00-0x1F, 0x7F)
static bool HasURLControlChars(const char *str)
{
	if (str == nullptr)
	{
		return true;
	}

	for (const char *p = str; *p != '\0'; ++p)
	{
		unsigned char ch = static_cast<unsigned char>(*p);
		if (ch <= 0x1F || ch == 0x7F)
		{
			return true;
		}
	}

	return false;
}

static cell_t CreateClient(IPluginContext *pContext, const cell_t *params)
{
	char *baseURL;
	pContext->LocalToString(params[1], &baseURL);

	if (!IsValidURL(baseURL))
	{
		pContext->ThrowNativeError("Invalid or empty base URL.");
		return BAD_HANDLE;
	}

	HTTPClient *client = new HTTPClient(baseURL);

	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());
	Handle_t hndl = handlesys->CreateHandleEx(htHTTPClient, client, &sec, nullptr, &err);
	if (hndl == BAD_HANDLE)
	{
		delete client;

		pContext->ThrowNativeError("Could not create HTTP client handle (error %d)", err);
		return BAD_HANDLE;
	}

	return hndl;
}

static cell_t SetClientHeader(IPluginContext *pContext, const cell_t *params)
{
	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	HTTPClient *client;
	Handle_t hndlClient = static_cast<Handle_t>(params[1]);
	if ((err=handlesys->ReadHandle(hndlClient, htHTTPClient, &sec, (void **)&client)) != HandleError_None)
	{
		return pContext->ThrowNativeError("Invalid HTTP client handle %x (error %d)", hndlClient, err);
	}

	char *name;
	pContext->LocalToString(params[2], &name);
	if (!IsValidHeaderName(name))
	{
		return pContext->ThrowNativeError("Invalid HTTP header name.");
	}

	char *value;
	pContext->LocalToString(params[3], &value);
	if (!IsValidHeaderValue(value))
	{
		return pContext->ThrowNativeError("Invalid HTTP header value.");
	}

	client->SetHeader(name, value);

	return 1;
}

static cell_t GetRequest(IPluginContext *pContext, const cell_t *params)
{
	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	HTTPClient *client;
	Handle_t hndlClient = static_cast<Handle_t>(params[1]);
	if ((err=handlesys->ReadHandle(hndlClient, htHTTPClient, &sec, (void **)&client)) != HandleError_None)
	{
		return pContext->ThrowNativeError("Invalid HTTP client handle %x (error %d)", hndlClient, err);
	}

	char *endpoint;
	pContext->LocalToString(params[2], &endpoint);
	if (HasURLControlChars(endpoint))
	{
		return pContext->ThrowNativeError("Invalid endpoint URL.");
	}

	IPluginFunction *callback = pContext->GetFunctionById(params[3]);
	if (callback == nullptr)
	{
		return pContext->ThrowNativeError("Invalid callback function.");
	}

	cell_t value = params[4];

	client->Request("GET", endpoint, nullptr, callback, value);

	return 1;
}

static cell_t PostRequest(IPluginContext *pContext, const cell_t *params)
{
	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	HTTPClient *client;
	Handle_t hndlClient = static_cast<Handle_t>(params[1]);
	if ((err=handlesys->ReadHandle(hndlClient, htHTTPClient, &sec, (void **)&client)) != HandleError_None)
	{
		return pContext->ThrowNativeError("Invalid HTTP client handle %x (error %d)", hndlClient, err);
	}

	char *endpoint;
	pContext->LocalToString(params[2], &endpoint);
	if (HasURLControlChars(endpoint))
	{
		return pContext->ThrowNativeError("Invalid endpoint URL.");
	}

	json_t *data;
	Handle_t hndlData = static_cast<Handle_t>(params[3]);
	if ((err=handlesys->ReadHandle(hndlData, htJSON, &sec, (void **)&data)) != HandleError_None)
	{
		return pContext->ThrowNativeError("Invalid data handle %x (error %d)", hndlData, err);
	}

	IPluginFunction *callback = pContext->GetFunctionById(params[4]);
	if (callback == nullptr)
	{
		return pContext->ThrowNativeError("Invalid callback function.");
	}

	cell_t value = params[5];

	client->Request("POST", endpoint, data, callback, value);

	return 1;
}

static cell_t PutRequest(IPluginContext *pContext, const cell_t *params)
{
	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	HTTPClient *client;
	Handle_t hndlClient = static_cast<Handle_t>(params[1]);
	if ((err=handlesys->ReadHandle(hndlClient, htHTTPClient, &sec, (void **)&client)) != HandleError_None)
	{
		return pContext->ThrowNativeError("Invalid HTTP client handle %x (error %d)", hndlClient, err);
	}

	char *endpoint;
	pContext->LocalToString(params[2], &endpoint);
	if (HasURLControlChars(endpoint))
	{
		return pContext->ThrowNativeError("Invalid endpoint URL.");
	}

	json_t *data;
	Handle_t hndlData = static_cast<Handle_t>(params[3]);
	if ((err=handlesys->ReadHandle(hndlData, htJSON, &sec, (void **)&data)) != HandleError_None)
	{
		return pContext->ThrowNativeError("Invalid data handle %x (error %d)", hndlData, err);
	}

	IPluginFunction *callback = pContext->GetFunctionById(params[4]);
	if (callback == nullptr)
	{
		return pContext->ThrowNativeError("Invalid callback function.");
	}

	cell_t value = params[5];

	client->Request("PUT", endpoint, data, callback, value);

	return 1;
}

static cell_t PatchRequest(IPluginContext *pContext, const cell_t *params)
{
	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	HTTPClient *client;
	Handle_t hndlClient = static_cast<Handle_t>(params[1]);
	if ((err=handlesys->ReadHandle(hndlClient, htHTTPClient, &sec, (void **)&client)) != HandleError_None)
	{
		return pContext->ThrowNativeError("Invalid HTTP client handle %x (error %d)", hndlClient, err);
	}

	char *endpoint;
	pContext->LocalToString(params[2], &endpoint);
	if (HasURLControlChars(endpoint))
	{
		return pContext->ThrowNativeError("Invalid endpoint URL.");
	}

	json_t *data;
	Handle_t hndlData = static_cast<Handle_t>(params[3]);
	if ((err=handlesys->ReadHandle(hndlData, htJSON, &sec, (void **)&data)) != HandleError_None)
	{
		return pContext->ThrowNativeError("Invalid data handle %x (error %d)", hndlData, err);
	}

	IPluginFunction *callback = pContext->GetFunctionById(params[4]);
	if (callback == nullptr)
	{
		return pContext->ThrowNativeError("Invalid callback function.");
	}

	cell_t value = params[5];

	client->Request("PATCH", endpoint, data, callback, value);

	return 1;
}

static cell_t DeleteRequest(IPluginContext *pContext, const cell_t *params)
{
	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	HTTPClient *client;
	Handle_t hndlClient = static_cast<Handle_t>(params[1]);
	if ((err=handlesys->ReadHandle(hndlClient, htHTTPClient, &sec, (void **)&client)) != HandleError_None)
	{
		return pContext->ThrowNativeError("Invalid HTTP client handle %x (error %d)", hndlClient, err);
	}

	char *endpoint;
	pContext->LocalToString(params[2], &endpoint);
	if (HasURLControlChars(endpoint))
	{
		return pContext->ThrowNativeError("Invalid endpoint URL.");
	}

	IPluginFunction *callback = pContext->GetFunctionById(params[3]);
	if (callback == nullptr)
	{
		return pContext->ThrowNativeError("Invalid callback function.");
	}

	cell_t value = params[4];

	client->Request("DELETE", endpoint, nullptr, callback, value);

	return 1;
}

static cell_t DownloadFile(IPluginContext *pContext, const cell_t *params)
{
	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	HTTPClient *client;
	Handle_t hndlClient = static_cast<Handle_t>(params[1]);
	if ((err=handlesys->ReadHandle(hndlClient, htHTTPClient, &sec, (void **)&client)) != HandleError_None)
	{
		return pContext->ThrowNativeError("Invalid HTTP client handle %x (error %d)", hndlClient, err);
	}

	char *endpoint;
	pContext->LocalToString(params[2], &endpoint);
	if (HasURLControlChars(endpoint))
	{
		return pContext->ThrowNativeError("Invalid endpoint URL.");
	}

	char *path;
	pContext->LocalToString(params[3], &path);

	IPluginFunction *callback = pContext->GetFunctionById(params[4]);
	if (callback == nullptr)
	{
		return pContext->ThrowNativeError("Invalid callback function.");
	}

	cell_t value = params[5];

	client->DownloadFile(endpoint, path, callback, value);

	return 1;
}

static cell_t UploadFile(IPluginContext *pContext, const cell_t *params)
{
	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	HTTPClient *client;
	Handle_t hndlClient = static_cast<Handle_t>(params[1]);
	if ((err=handlesys->ReadHandle(hndlClient, htHTTPClient, &sec, (void **)&client)) != HandleError_None)
	{
		return pContext->ThrowNativeError("Invalid HTTP client handle %x (error %d)", hndlClient, err);
	}

	char *endpoint;
	pContext->LocalToString(params[2], &endpoint);
	if (HasURLControlChars(endpoint))
	{
		return pContext->ThrowNativeError("Invalid endpoint URL.");
	}

	char *path;
	pContext->LocalToString(params[3], &path);

	IPluginFunction *callback = pContext->GetFunctionById(params[4]);
	if (callback == nullptr)
	{
		return pContext->ThrowNativeError("Invalid callback function.");
	}

	cell_t value = params[5];

	client->UploadFile(endpoint, path, callback, value);

	return 1;
}

static cell_t GetClientConnectTimeout(IPluginContext *pContext, const cell_t *params)
{
	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	HTTPClient *client;
	Handle_t hndlClient = static_cast<Handle_t>(params[1]);
	if ((err=handlesys->ReadHandle(hndlClient, htHTTPClient, &sec, (void **)&client)) != HandleError_None)
	{
		return pContext->ThrowNativeError("Invalid HTTP client handle %x (error %d)", hndlClient, err);
	}

	return client->GetConnectTimeout();
}

static cell_t SetClientConnectTimeout(IPluginContext *pContext, const cell_t *params)
{
	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	HTTPClient *client;
	Handle_t hndlClient = static_cast<Handle_t>(params[1]);
	if ((err=handlesys->ReadHandle(hndlClient, htHTTPClient, &sec, (void **)&client)) != HandleError_None)
	{
		return pContext->ThrowNativeError("Invalid HTTP client handle %x (error %d)", hndlClient, err);
	}

	client->SetConnectTimeout(params[2]);

	return 1;
}

static cell_t GetClientFollowLocation(IPluginContext *pContext, const cell_t *params)
{
	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	HTTPClient *client;
	Handle_t hndlClient = static_cast<Handle_t>(params[1]);
	if ((err=handlesys->ReadHandle(hndlClient, htHTTPClient, &sec, (void **)&client)) != HandleError_None)
	{
		return pContext->ThrowNativeError("Invalid HTTP client handle %x (error %d)", hndlClient, err);
	}

	return client->GetFollowLocation();
}

static cell_t SetClientFollowLocation(IPluginContext *pContext, const cell_t *params)
{
	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	HTTPClient *client;
	Handle_t hndlClient = static_cast<Handle_t>(params[1]);
	if ((err=handlesys->ReadHandle(hndlClient, htHTTPClient, &sec, (void **)&client)) != HandleError_None)
	{
		return pContext->ThrowNativeError("Invalid HTTP client handle %x (error %d)", hndlClient, err);
	}

	client->SetFollowLocation(params[2] == 1);

	return 1;
}

static cell_t GetClientTimeout(IPluginContext *pContext, const cell_t *params)
{
	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	HTTPClient *client;
	Handle_t hndlClient = static_cast<Handle_t>(params[1]);
	if ((err=handlesys->ReadHandle(hndlClient, htHTTPClient, &sec, (void **)&client)) != HandleError_None)
	{
		return pContext->ThrowNativeError("Invalid HTTP client handle %x (error %d)", hndlClient, err);
	}

	return client->GetTimeout();
}

static cell_t SetClientTimeout(IPluginContext *pContext, const cell_t *params)
{
	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	HTTPClient *client;
	Handle_t hndlClient = static_cast<Handle_t>(params[1]);
	if ((err=handlesys->ReadHandle(hndlClient, htHTTPClient, &sec, (void **)&client)) != HandleError_None)
	{
		return pContext->ThrowNativeError("Invalid HTTP client handle %x (error %d)", hndlClient, err);
	}

	client->SetTimeout(params[2]);

	return 1;
}

static cell_t GetClientMaxSendSpeed(IPluginContext *pContext, const cell_t *params)
{
	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	HTTPClient *client;
	Handle_t hndlClient = static_cast<Handle_t>(params[1]);
	if ((err=handlesys->ReadHandle(hndlClient, htHTTPClient, &sec, (void **)&client)) != HandleError_None)
	{
		return pContext->ThrowNativeError("Invalid HTTP client handle %x (error %d)", hndlClient, err);
	}

	return client->GetMaxSendSpeed();
}

static cell_t SetClientMaxSendSpeed(IPluginContext *pContext, const cell_t *params)
{
	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	HTTPClient *client;
	Handle_t hndlClient = static_cast<Handle_t>(params[1]);
	if ((err=handlesys->ReadHandle(hndlClient, htHTTPClient, &sec, (void **)&client)) != HandleError_None)
	{
		return pContext->ThrowNativeError("Invalid HTTP client handle %x (error %d)", hndlClient, err);
	}

	client->SetMaxSendSpeed(params[2]);

	return 1;
}

static cell_t GetClientMaxRecvSpeed(IPluginContext *pContext, const cell_t *params)
{
	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	HTTPClient *client;
	Handle_t hndlClient = static_cast<Handle_t>(params[1]);
	if ((err=handlesys->ReadHandle(hndlClient, htHTTPClient, &sec, (void **)&client)) != HandleError_None)
	{
		return pContext->ThrowNativeError("Invalid HTTP client handle %x (error %d)", hndlClient, err);
	}

	return client->GetMaxRecvSpeed();
}

static cell_t SetClientMaxRecvSpeed(IPluginContext *pContext, const cell_t *params)
{
	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	HTTPClient *client;
	Handle_t hndlClient = static_cast<Handle_t>(params[1]);
	if ((err=handlesys->ReadHandle(hndlClient, htHTTPClient, &sec, (void **)&client)) != HandleError_None)
	{
		return pContext->ThrowNativeError("Invalid HTTP client handle %x (error %d)", hndlClient, err);
	}

	client->SetMaxRecvSpeed(params[2]);

	return 1;
}

static cell_t CreateRequest(IPluginContext *pContext, const cell_t *params)
{
	char *url;
	pContext->LocalToString(params[1], &url);

	if (!IsValidURL(url))
	{
		pContext->ThrowNativeError("Invalid or empty URL.");
		return BAD_HANDLE;
	}

	HTTPRequest *request = new HTTPRequest(url);

	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());
	Handle_t hndlRequest = handlesys->CreateHandleEx(htHTTPRequest, request, &sec, nullptr, &err);
	if (hndlRequest == BAD_HANDLE)
	{
		delete request;

		pContext->ThrowNativeError("Could not create HTTPRequest handle (error %d)", err);
		return BAD_HANDLE;
	}

	return hndlRequest;
}

static cell_t AppendRequestFormParam(IPluginContext *pContext, const cell_t *params)
{
	HTTPRequest *request = GetRequestFromHandle(pContext, params[1]);
	if (request == nullptr)
	{
		return 0;
	}

	char *name;
	pContext->LocalToString(params[2], &name);

	if (name[0] == '\0')
	{
		return pContext->ThrowNativeError("Parameter name cannot be empty.");
	}

	char value[8192];
	{
		DetectExceptions eh(pContext);
		smutils->FormatString(value, sizeof(value), pContext, params, 3);

		if (eh.HasException())
		{
			return 0;
		}
	}

	request->AppendFormParam(name, value);

	return 1;
}

static cell_t AppendRequestQueryParam(IPluginContext *pContext, const cell_t *params)
{
	HTTPRequest *request = GetRequestFromHandle(pContext, params[1]);
	if (request == nullptr)
	{
		return 0;
	}

	char *name;
	pContext->LocalToString(params[2], &name);

	if (name[0] == '\0')
	{
		return pContext->ThrowNativeError("Parameter name cannot be empty.");
	}

	char value[8192];
	{
		DetectExceptions eh(pContext);
		smutils->FormatString(value, sizeof(value), pContext, params, 3);

		if (eh.HasException())
		{
			return 0;
		}
	}

	request->AppendQueryParam(name, value);

	return 1;
}

static cell_t SetRequestBasicAuth(IPluginContext *pContext, const cell_t *params)
{
	HTTPRequest *request = GetRequestFromHandle(pContext, params[1]);
	if (request == nullptr)
	{
		return 0;
	}

	char *username;
	pContext->LocalToString(params[2], &username);
	if (username == nullptr || strchr(username, ':') != nullptr || HasURLControlChars(username))
	{
		return pContext->ThrowNativeError("Invalid Basic Auth username.");
	}

	char *password;
	pContext->LocalToString(params[3], &password);
	if (password == nullptr || HasURLControlChars(password))
	{
		return pContext->ThrowNativeError("Invalid Basic Auth password.");
	}

	request->SetBasicAuth(username, password);

	return 1;
}

static cell_t SetRequestHeader(IPluginContext *pContext, const cell_t *params)
{
	HTTPRequest *request = GetRequestFromHandle(pContext, params[1]);
	if (request == nullptr)
	{
		return 0;
	}

	char *name;
	pContext->LocalToString(params[2], &name);
	if (!IsValidHeaderName(name))
	{
		return pContext->ThrowNativeError("Invalid HTTP header name.");
	}

	char value[8192];
	{
		DetectExceptions eh(pContext);
		smutils->FormatString(value, sizeof(value), pContext, params, 3);

		if (eh.HasException())
		{
			return 0;
		}
	}

	if (!IsValidHeaderValue(value))
	{
		return pContext->ThrowNativeError("Invalid HTTP header value.");
	}

	request->SetHeader(name, value);

	return 1;
}

static cell_t PerformGetRequest(IPluginContext *pContext, const cell_t *params)
{
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	HTTPRequest *request = GetRequestFromHandle(pContext, params[1]);
	if (request == nullptr)
	{
		return 0;
	}

	cell_t value = params[3];

	// Create and validate the completion forward before queuing the request
	IChangeableForward *forward = CreateCompletionForward(pContext, params[2]);
	if (forward == nullptr)
	{
		return 0;
	}

	request->Perform("GET", nullptr, forward, value);

	handlesys->FreeHandle(params[1], &sec);

	return 1;
}

static cell_t PerformPostRequest(IPluginContext *pContext, const cell_t *params)
{
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	HTTPRequest *request = GetRequestFromHandle(pContext, params[1]);
	if (request == nullptr)
	{
		return 0;
	}

	json_t *data = GetJSONFromHandle(pContext, params[2]);
	if (data == nullptr)
	{
		return 0;
	}

	cell_t value = params[4];

	// Create and validate the completion forward before queuing the request
	IChangeableForward *forward = CreateCompletionForward(pContext, params[3]);
	if (forward == nullptr)
	{
		return 0;
	}

	request->Perform("POST", data, forward, value);

	handlesys->FreeHandle(params[1], &sec);

	return 1;
}

static cell_t PerformPutRequest(IPluginContext *pContext, const cell_t *params)
{
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	HTTPRequest *request = GetRequestFromHandle(pContext, params[1]);
	if (request == nullptr)
	{
		return 0;
	}

	json_t *data = GetJSONFromHandle(pContext, params[2]);
	if (data == nullptr)
	{
		return 0;
	}

	cell_t value = params[4];

	// Create and validate the completion forward before queuing the request
	IChangeableForward *forward = CreateCompletionForward(pContext, params[3]);
	if (forward == nullptr)
	{
		return 0;
	}

	request->Perform("PUT", data, forward, value);

	handlesys->FreeHandle(params[1], &sec);

	return 1;
}

static cell_t PerformPatchRequest(IPluginContext *pContext, const cell_t *params)
{
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	HTTPRequest *request = GetRequestFromHandle(pContext, params[1]);
	if (request == nullptr)
	{
		return 0;
	}

	json_t *data = GetJSONFromHandle(pContext, params[2]);
	if (data == nullptr)
	{
		return 0;
	}

	cell_t value = params[4];

	// Create and validate the completion forward before queuing the request
	IChangeableForward *forward = CreateCompletionForward(pContext, params[3]);
	if (forward == nullptr)
	{
		return 0;
	}

	request->Perform("PATCH", data, forward, value);

	handlesys->FreeHandle(params[1], &sec);

	return 1;
}

static cell_t PerformDeleteRequest(IPluginContext *pContext, const cell_t *params)
{
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	HTTPRequest *request = GetRequestFromHandle(pContext, params[1]);
	if (request == nullptr)
	{
		return 0;
	}

	cell_t value = params[3];

	// Create and validate the completion forward before queuing the request
	IChangeableForward *forward = CreateCompletionForward(pContext, params[2]);
	if (forward == nullptr)
	{
		return 0;
	}

	request->Perform("DELETE", nullptr, forward, value);

	handlesys->FreeHandle(params[1], &sec);

	return 1;
}

static cell_t PerformDownloadFile(IPluginContext *pContext, const cell_t *params)
{
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	HTTPRequest *request = GetRequestFromHandle(pContext, params[1]);
	if (request == nullptr)
	{
		return 0;
	}

	char *path;
	pContext->LocalToString(params[2], &path);

	cell_t value = params[4];

	// Create and validate the completion forward before queuing the request
	IChangeableForward *forward = CreateCompletionForward(pContext, params[3]);
	if (forward == nullptr)
	{
		return 0;
	}

	request->DownloadFile(path, forward, value);

	handlesys->FreeHandle(params[1], &sec);

	return 1;
}

static cell_t PerformUploadFile(IPluginContext *pContext, const cell_t *params)
{
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	HTTPRequest *request = GetRequestFromHandle(pContext, params[1]);
	if (request == nullptr)
	{
		return 0;
	}

	char *path;
	pContext->LocalToString(params[2], &path);

	cell_t value = params[4];

	// Create and validate the completion forward before queuing the request
	IChangeableForward *forward = CreateCompletionForward(pContext, params[3]);
	if (forward == nullptr)
	{
		return 0;
	}

	request->UploadFile(path, forward, value);

	handlesys->FreeHandle(params[1], &sec);

	return 1;
}

static cell_t PerformPostForm(IPluginContext *pContext, const cell_t *params)
{
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	HTTPRequest *request = GetRequestFromHandle(pContext, params[1]);
	if (request == nullptr)
	{
		return 0;
	}

	cell_t value = params[3];

	// Create and validate the completion forward before queuing the request
	IChangeableForward *forward = CreateCompletionForward(pContext, params[2]);
	if (forward == nullptr)
	{
		return 0;
	}

	request->PostForm(forward, value);

	handlesys->FreeHandle(params[1], &sec);

	return 1;
}

static cell_t GetRequestConnectTimeout(IPluginContext *pContext, const cell_t *params)
{
	HTTPRequest *request = GetRequestFromHandle(pContext, params[1]);
	if (request == nullptr)
	{
		return 0;
	}

	return request->GetConnectTimeout();
}

static cell_t SetRequestConnectTimeout(IPluginContext *pContext, const cell_t *params)
{
	HTTPRequest *request = GetRequestFromHandle(pContext, params[1]);
	if (request == nullptr)
	{
		return 0;
	}

	request->SetConnectTimeout(params[2]);

	return 1;
}

static cell_t GetRequestMaxRedirects(IPluginContext *pContext, const cell_t *params)
{
	HTTPRequest *request = GetRequestFromHandle(pContext, params[1]);
	if (request == nullptr)
	{
		return 0;
	}

	return request->GetMaxRedirects();
}

static cell_t SetRequestMaxRedirects(IPluginContext *pContext, const cell_t *params)
{
	HTTPRequest *request = GetRequestFromHandle(pContext, params[1]);
	if (request == nullptr)
	{
		return 0;
	}

	request->SetMaxRedirects(params[2]);

	return 1;
}

static cell_t GetRequestMaxRecvSpeed(IPluginContext *pContext, const cell_t *params)
{
	HTTPRequest *request = GetRequestFromHandle(pContext, params[1]);
	if (request == nullptr)
	{
		return 0;
	}

	return request->GetMaxRecvSpeed();
}

static cell_t SetRequestMaxRecvSpeed(IPluginContext *pContext, const cell_t *params)
{
	HTTPRequest *request = GetRequestFromHandle(pContext, params[1]);
	if (request == nullptr)
	{
		return 0;
	}

	request->SetMaxRecvSpeed(params[2]);

	return 1;
}

static cell_t GetRequestMaxSendSpeed(IPluginContext *pContext, const cell_t *params)
{
	HTTPRequest *request = GetRequestFromHandle(pContext, params[1]);
	if (request == nullptr)
	{
		return 0;
	}

	return request->GetMaxSendSpeed();
}

static cell_t SetRequestMaxSendSpeed(IPluginContext *pContext, const cell_t *params)
{
	HTTPRequest *request = GetRequestFromHandle(pContext, params[1]);
	if (request == nullptr)
	{
		return 0;
	}

	request->SetMaxSendSpeed(params[2]);

	return 1;
}

static cell_t GetRequestTimeout(IPluginContext *pContext, const cell_t *params)
{
	HTTPRequest *request = GetRequestFromHandle(pContext, params[1]);
	if (request == nullptr)
	{
		return 0;
	}

	return request->GetTimeout();
}

static cell_t SetRequestTimeout(IPluginContext *pContext, const cell_t *params)
{
	HTTPRequest *request = GetRequestFromHandle(pContext, params[1]);
	if (request == nullptr)
	{
		return 0;
	}

	request->SetTimeout(params[2]);

	return 1;
}

static cell_t GetResponseData(IPluginContext *pContext, const cell_t *params)
{
	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	struct HTTPResponse *response;
	Handle_t hndlResponse = static_cast<Handle_t>(params[1]);
	if ((err=handlesys->ReadHandle(hndlResponse, htHTTPResponse, &sec, (void **)&response)) != HandleError_None)
	{
		pContext->ThrowNativeError("Invalid HTTP response handle %x (error %d)", hndlResponse, err);
		return BAD_HANDLE;
	}

	/* Return the same handle every time we get the HTTP response data */
	if (response->hndlData == BAD_HANDLE)
	{
		// Guard against empty responses (e.g. HTTP 204 No Content) where response->body is nullptr
		if (response->body == nullptr || response->body[0] == '\0')
		{
			pContext->ThrowNativeError("HTTP response body is empty.");
			return BAD_HANDLE;
		}

		json_error_t error;
		response->data = json_loads(response->body, 0, &error);
		if (response->data == nullptr)
		{
			pContext->ThrowNativeError("Invalid JSON in line %d, column %d: %s", error.line, error.column, error.text);
			return BAD_HANDLE;
		}

		response->hndlData = handlesys->CreateHandleEx(htJSON, response->data, &sec, nullptr, &err);
		if (response->hndlData == BAD_HANDLE)
		{
			json_decref(response->data);
			response->data = nullptr;

			pContext->ThrowNativeError("Could not create data handle (error %d)", err);
			return BAD_HANDLE;
		}
	}

	return response->hndlData;
}

static cell_t GetResponseStatus(IPluginContext *pContext, const cell_t *params)
{
	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	struct HTTPResponse *response;
	Handle_t hndlResponse = static_cast<Handle_t>(params[1]);
	if ((err=handlesys->ReadHandle(hndlResponse, htHTTPResponse, &sec, (void **)&response)) != HandleError_None)
	{
		return pContext->ThrowNativeError("Invalid HTTP response handle %x (error %d)", hndlResponse, err);
	}

	return response->status;
}

static cell_t GetResponseHeader(IPluginContext *pContext, const cell_t *params)
{
	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	struct HTTPResponse *response;
	Handle_t hndlResponse = static_cast<Handle_t>(params[1]);
	if ((err=handlesys->ReadHandle(hndlResponse, htHTTPResponse, &sec, (void **)&response)) != HandleError_None)
	{
		return pContext->ThrowNativeError("Invalid HTTP response handle %x (error %d)", hndlResponse, err);
	}

	char *name;
	pContext->LocalToString(params[2], &name);

	// Lowercase on the stack for typical header names (< 128 bytes) to avoid game-thread heap allocations
	size_t nameLen = strlen(name);
	char stackName[128];
	std::string heapName;
	const char *lookupName = nullptr;

	if (nameLen < sizeof(stackName))
	{
		for (size_t i = 0; i < nameLen; i++)
		{
			stackName[i] = static_cast<char>(tolower(static_cast<unsigned char>(name[i])));
		}
		stackName[nameLen] = '\0';
		lookupName = stackName;
	}
	else
	{
		heapName.assign(name, nameLen);
		for (char &ch : heapName)
		{
			ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
		}
		lookupName = heapName.c_str();
	}

	HTTPHeaderMap::Result header = response->headers.find(lookupName);

	if (!header.found())
	{
		return 0;
	}

	pContext->StringToLocalUTF8(params[3], params[4], header->value.c_str(), nullptr);

	return 1;
}


const sp_nativeinfo_t http_natives[] =
{
	{"HTTPClient.HTTPClient",			CreateClient},
	{"HTTPClient.SetHeader",			SetClientHeader},
	{"HTTPClient.Get",					GetRequest},
	{"HTTPClient.Post",					PostRequest},
	{"HTTPClient.Put",					PutRequest},
	{"HTTPClient.Patch",				PatchRequest},
	{"HTTPClient.Delete",				DeleteRequest},
	{"HTTPClient.DownloadFile",			DownloadFile},
	{"HTTPClient.UploadFile",			UploadFile},
	{"HTTPClient.ConnectTimeout.get",	GetClientConnectTimeout},
	{"HTTPClient.ConnectTimeout.set",	SetClientConnectTimeout},
	{"HTTPClient.FollowLocation.get",	GetClientFollowLocation},
	{"HTTPClient.FollowLocation.set",	SetClientFollowLocation},
	{"HTTPClient.Timeout.get",			GetClientTimeout},
	{"HTTPClient.Timeout.set",			SetClientTimeout},
	{"HTTPClient.MaxSendSpeed.get",		GetClientMaxSendSpeed},
	{"HTTPClient.MaxSendSpeed.set",		SetClientMaxSendSpeed},
	{"HTTPClient.MaxRecvSpeed.get",		GetClientMaxRecvSpeed},
	{"HTTPClient.MaxRecvSpeed.set",		SetClientMaxRecvSpeed},
	{"HTTPRequest.HTTPRequest",			CreateRequest},
	{"HTTPRequest.AppendFormParam",		AppendRequestFormParam},
	{"HTTPRequest.AppendQueryParam",	AppendRequestQueryParam},
	{"HTTPRequest.SetBasicAuth",		SetRequestBasicAuth},
	{"HTTPRequest.SetHeader",			SetRequestHeader},
	{"HTTPRequest.Get",					PerformGetRequest},
	{"HTTPRequest.Post",				PerformPostRequest},
	{"HTTPRequest.Put",					PerformPutRequest},
	{"HTTPRequest.Patch",				PerformPatchRequest},
	{"HTTPRequest.Delete",				PerformDeleteRequest},
	{"HTTPRequest.DownloadFile",		PerformDownloadFile},
	{"HTTPRequest.UploadFile",			PerformUploadFile},
	{"HTTPRequest.PostForm",			PerformPostForm},
	{"HTTPRequest.ConnectTimeout.get",	GetRequestConnectTimeout},
	{"HTTPRequest.ConnectTimeout.set",	SetRequestConnectTimeout},
	{"HTTPRequest.MaxRedirects.get",	GetRequestMaxRedirects},
	{"HTTPRequest.MaxRedirects.set",	SetRequestMaxRedirects},
	{"HTTPRequest.MaxRecvSpeed.get",	GetRequestMaxRecvSpeed},
	{"HTTPRequest.MaxRecvSpeed.set",	SetRequestMaxRecvSpeed},
	{"HTTPRequest.MaxSendSpeed.get",	GetRequestMaxSendSpeed},
	{"HTTPRequest.MaxSendSpeed.set",	SetRequestMaxSendSpeed},
	{"HTTPRequest.Timeout.get",			GetRequestTimeout},
	{"HTTPRequest.Timeout.set",			SetRequestTimeout},
	{"HTTPResponse.Data.get",			GetResponseData},
	{"HTTPResponse.Status.get",			GetResponseStatus},
	{"HTTPResponse.GetHeader",			GetResponseHeader},

	{nullptr,								nullptr}
};
