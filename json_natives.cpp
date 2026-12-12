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

// Suppress unused params argument on parameterless constructors
static cell_t CreateObject(IPluginContext *pContext, const cell_t * /*params*/)
{
	json_t *object = json_object();

	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());
	Handle_t hndl = handlesys->CreateHandleEx(htJSON, object, &sec, nullptr, &err);
	if (hndl == BAD_HANDLE)
	{
		json_decref(object);

		pContext->ThrowNativeError("Could not create object handle (error %d)", err);
		return BAD_HANDLE;
	}

	return hndl;
}

static cell_t GetObjectSize(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	return json_object_size(object);
}

static cell_t GetObjectValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return BAD_HANDLE;
	}

	char *key;
	pContext->LocalToString(params[2], &key);

	json_t *value = json_object_get(object, key);
	if (value == nullptr)
	{
		pContext->ThrowNativeError("Could not retrieve value for key '%s'", key);
		return BAD_HANDLE;
	}

	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());
	Handle_t hndlValue = handlesys->CreateHandleEx(htJSON, value, &sec, nullptr, &err);
	if (hndlValue == BAD_HANDLE)
	{
		pContext->ThrowNativeError("Could not create value handle (error %d)", err);
		return BAD_HANDLE;
	}

	// Increase the reference counter, meaning the value handle must be
	// freed via delete or CloseHandle().
	json_incref(value);

	return hndlValue;
}

static cell_t GetObjectBoolValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	char *key;
	pContext->LocalToString(params[2], &key);

	json_t *value = json_object_get(object, key);
	if (value == nullptr)
	{
		return pContext->ThrowNativeError("Could not retrieve value for key '%s'", key);
	}

	return json_boolean_value(value);
}

static cell_t GetObjectFloatValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	char *key;
	pContext->LocalToString(params[2], &key);

	json_t *value = json_object_get(object, key);
	if (value == nullptr)
	{
		return pContext->ThrowNativeError("Could not retrieve value for key '%s'", key);
	}

	return sp_ftoc(static_cast<float>(json_number_value(value)));
}

static cell_t GetObjectIntValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	char *key;
	pContext->LocalToString(params[2], &key);

	json_t *value = json_object_get(object, key);
	if (value == nullptr)
	{
		return pContext->ThrowNativeError("Could not retrieve value for key '%s'", key);
	}

	return static_cast<cell_t>(json_integer_value(value));
}

static cell_t GetObjectInt64Value(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	char *key;
	pContext->LocalToString(params[2], &key);

	json_t *value = json_object_get(object, key);
	if (value == nullptr)
	{
		return 0;
	}

	// Allocate 24 bytes (INT64_MIN is 20 digits + sign + null terminator = 21 bytes minimum)
	char result[24];
	snprintf(result, sizeof(result), "%" JSON_INTEGER_FORMAT, json_integer_value(value));
	pContext->StringToLocalUTF8(params[3], params[4], result, nullptr);

	return 1;
}

static cell_t GetObjectStringValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	char *key;
	pContext->LocalToString(params[2], &key);

	json_t *value = json_object_get(object, key);
	if (value == nullptr)
	{
		return 0;
	}

	const char *result = json_string_value(value);
	if (result == nullptr)
	{
		return 0;
	}

	pContext->StringToLocalUTF8(params[3], params[4], result, nullptr);

	return 1;
}

static cell_t IsObjectNullValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	char *key;
	pContext->LocalToString(params[2], &key);

	json_t *value = json_object_get(object, key);
	if (value == nullptr)
	{
		return pContext->ThrowNativeError("Could not retrieve value for key '%s'", key);
	}

	return json_is_null(value);
}

static cell_t IsObjectKeyValid(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	char *key;
	pContext->LocalToString(params[2], &key);

	return json_object_get(object, key) != nullptr;
}

static cell_t SetObjectValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	char *key;
	pContext->LocalToString(params[2], &key);

	json_t *value = GetJSONFromHandle(pContext, params[3]);
	if (value == nullptr)
	{
		return 0;
	}

	return (json_object_set(object, key, value) == 0);
}

static cell_t SetObjectBoolValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	char *key;
	pContext->LocalToString(params[2], &key);

	json_t *value = json_boolean(params[3]);

	return (json_object_set_new(object, key, value) == 0);
}

static cell_t SetObjectFloatValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	char *key;
	pContext->LocalToString(params[2], &key);

	json_t *value = json_real(sp_ctof(params[3]));

	return (json_object_set_new(object, key, value) == 0);
}

static cell_t SetObjectIntValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	char *key;
	pContext->LocalToString(params[2], &key);

	json_t *value = json_integer(params[3]);

	return (json_object_set_new(object, key, value) == 0);
}

static cell_t SetObjectInt64Value(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	char *key;
	pContext->LocalToString(params[2], &key);

	char *val;
	pContext->LocalToString(params[3], &val);

	json_t *value = json_integer(strtoll(val, nullptr, 10));

	return (json_object_set_new(object, key, value) == 0);
}

static cell_t SetObjectNullValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	char *key;
	pContext->LocalToString(params[2], &key);

	json_t *value = json_null();

	return (json_object_set_new(object, key, value) == 0);
}

static cell_t SetObjectStringValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	char *key;
	pContext->LocalToString(params[2], &key);

	char *val;
	pContext->LocalToString(params[3], &val);

	json_t *value = json_string(val);
	if (value == nullptr)
	{
		return pContext->ThrowNativeError("String value is not valid UTF-8.");
	}

	return (json_object_set_new(object, key, value) == 0);
}

static cell_t RemoveFromObject(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	char *key;
	pContext->LocalToString(params[2], &key);

	return (json_object_del(object, key) == 0);
}

static cell_t ClearObject(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	return (json_object_clear(object) == 0);
}

// Suppress unused params argument on parameterless constructors
static cell_t CreateObjectKeys(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return BAD_HANDLE;
	}

	struct JSONObjectKeys *keys = new struct JSONObjectKeys(object);

	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());
	Handle_t hndlKeys = handlesys->CreateHandleEx(htJSONObjectKeys, keys, &sec, nullptr, &err);
	if (hndlKeys == BAD_HANDLE)
	{
		delete keys;

		pContext->ThrowNativeError("Could not create object keys handle (error %d)", err);
		return BAD_HANDLE;
	}

	return hndlKeys;
}

static cell_t ReadObjectKey(IPluginContext *pContext, const cell_t *params)
{
	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());

	struct JSONObjectKeys *keys;
	Handle_t hndlKeys = static_cast<Handle_t>(params[1]);
	if ((err=handlesys->ReadHandle(hndlKeys, htJSONObjectKeys, &sec, (void **)&keys)) != HandleError_None)
	{
		return pContext->ThrowNativeError("Invalid object keys handle %x (error %d)", hndlKeys, err);
	}

	const char *key = keys->GetKey();
	if (key == nullptr)
	{
		return 0;
	}

	pContext->StringToLocalUTF8(params[2], params[3], key, nullptr);
	keys->Next();

	return 1;
}

// Suppress unused params argument on parameterless constructors
static cell_t CreateArray(IPluginContext *pContext, const cell_t * /*params*/)
{
	json_t *object = json_array();

	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());
	Handle_t hndl = handlesys->CreateHandleEx(htJSON, object, &sec, nullptr, &err);
	if (hndl == BAD_HANDLE)
	{
		json_decref(object);

		pContext->ThrowNativeError("Could not create array handle.");
		return BAD_HANDLE;
	}

	return hndl;
}

static cell_t GetArraySize(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	return json_array_size(object);
}

static cell_t GetArrayValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return BAD_HANDLE;
	}

	int index = params[2];
	if (index < 0)
	{
		return pContext->ThrowNativeError("Array index %d cannot be negative.", index);
	}

	json_t *value = json_array_get(object, index);
	if (value == nullptr)
	{
		pContext->ThrowNativeError("Could not retrieve value at index %d", index);
		return BAD_HANDLE;
	}

	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());
	Handle_t hndlValue = handlesys->CreateHandleEx(htJSON, value, &sec, nullptr, &err);
	if (hndlValue == BAD_HANDLE)
	{
		pContext->ThrowNativeError("Could not create value handle (error %d)", err);
		return BAD_HANDLE;
	}

	// Increase the reference counter, meaning the value handle must be
	// freed via delete or CloseHandle().
	json_incref(value);

	return hndlValue;
}

static cell_t GetArrayBoolValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	int index = params[2];
	if (index < 0)
	{
		return pContext->ThrowNativeError("Array index %d cannot be negative.", index);
	}

	json_t *value = json_array_get(object, index);
	if (value == nullptr)
	{
		return pContext->ThrowNativeError("Could not retrieve value at index %d", index);
	}

	return json_boolean_value(value);
}

static cell_t GetArrayFloatValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	int index = params[2];
	if (index < 0)
	{
		return pContext->ThrowNativeError("Array index %d cannot be negative.", index);
	}

	json_t *value = json_array_get(object, index);
	if (value == nullptr)
	{
		return pContext->ThrowNativeError("Could not retrieve value at index %d", index);
	}

	return sp_ftoc(static_cast<float>(json_number_value(value)));
}

static cell_t GetArrayIntValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	int index = params[2];
	if (index < 0)
	{
		return pContext->ThrowNativeError("Array index %d cannot be negative.", index);
	}

	json_t *value = json_array_get(object, index);
	if (value == nullptr)
	{
		return pContext->ThrowNativeError("Could not retrieve value at index %d", index);
	}

	return static_cast<cell_t>(json_integer_value(value));
}

static cell_t GetArrayInt64Value(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	int index = params[2];
	if (index < 0)
	{
		return pContext->ThrowNativeError("Array index %d cannot be negative.", index);
	}

	json_t *value = json_array_get(object, index);
	if (value == nullptr)
	{
		return pContext->ThrowNativeError("Could not retrieve value at index %d", index);
	}

	// Allocate 24 bytes (INT64_MIN is 20 digits + sign + null terminator = 21 bytes minimum)
	char result[24];
	snprintf(result, sizeof(result), "%" JSON_INTEGER_FORMAT, json_integer_value(value));
	pContext->StringToLocalUTF8(params[3], params[4], result, nullptr);

	return 1;
}

static cell_t GetArrayStringValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	int index = params[2];
	if (index < 0)
	{
		return pContext->ThrowNativeError("Array index %d cannot be negative.", index);
	}

	json_t *value = json_array_get(object, index);
	if (value == nullptr)
	{
		return pContext->ThrowNativeError("Could not retrieve value at index %d", index);
	}

	const char *result = json_string_value(value);
	if (result == nullptr)
	{
		return 0;
	}

	pContext->StringToLocalUTF8(params[3], params[4], result, nullptr);

	return 1;
}

static cell_t IsArrayNullValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	int index = params[2];
	if (index < 0)
	{
		return pContext->ThrowNativeError("Array index %d cannot be negative.", index);
	}

	json_t *value = json_array_get(object, index);
	if (value == nullptr)
	{
		return pContext->ThrowNativeError("Could not retrieve value at index %d", index);
	}

	return json_is_null(value);
}

static cell_t SetArrayValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	int index = params[2];
	if (index < 0)
	{
		return pContext->ThrowNativeError("Array index %d cannot be negative.", index);
	}

	json_t *value = GetJSONFromHandle(pContext, params[3]);
	if (value == nullptr)
	{
		return 0;
	}

	return (json_array_set(object, index, value) == 0);
}

static cell_t SetArrayBoolValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	int index = params[2];
	if (index < 0)
	{
		return pContext->ThrowNativeError("Array index %d cannot be negative.", index);
	}

	json_t *value = json_boolean(params[3]);

	return (json_array_set_new(object, index, value) == 0);
}

static cell_t SetArrayFloatValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	int index = params[2];
	if (index < 0)
	{
		return pContext->ThrowNativeError("Array index %d cannot be negative.", index);
	}

	json_t *value = json_real(sp_ctof(params[3]));

	return (json_array_set_new(object, index, value) == 0);
}

static cell_t SetArrayIntValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	int index = params[2];
	if (index < 0)
	{
		return pContext->ThrowNativeError("Array index %d cannot be negative.", index);
	}

	json_t *value = json_integer(params[3]);

	return (json_array_set_new(object, index, value) == 0);
}

static cell_t SetArrayInt64Value(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	int index = params[2];
	if (index < 0)
	{
		return pContext->ThrowNativeError("Array index %d cannot be negative.", index);
	}

	char *val;
	pContext->LocalToString(params[3], &val);

	json_t *value = json_integer(json_strtoint(val, nullptr, 10));

	return (json_array_set_new(object, index, value) == 0);
}

static cell_t SetArrayNullValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	int index = params[2];
	if (index < 0)
	{
		return pContext->ThrowNativeError("Array index %d cannot be negative.", index);
	}

	json_t *value = json_null();

	return (json_array_set_new(object, index, value) == 0);
}

static cell_t SetArrayStringValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	int index = params[2];
	if (index < 0)
	{
		return pContext->ThrowNativeError("Array index %d cannot be negative.", index);
	}

	char *val;
	pContext->LocalToString(params[3], &val);

	json_t *value = json_string(val);
	if (value == nullptr)
	{
		return pContext->ThrowNativeError("String value is not valid UTF-8.");
	}

	return (json_array_set_new(object, index, value) == 0);
}

static cell_t PushArrayValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	json_t *value = GetJSONFromHandle(pContext, params[2]);
	if (value == nullptr)
	{
		return 0;
	}

	return (json_array_append(object, value) == 0);
}

static cell_t PushArrayBoolValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	json_t *value = json_boolean(params[2]);

	return (json_array_append_new(object, value) == 0);
}

static cell_t PushArrayFloatValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	json_t *value = json_real(sp_ctof(params[2]));

	return (json_array_append_new(object, value) == 0);
}

static cell_t PushArrayIntValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	json_t *value = json_integer(params[2]);

	return (json_array_append_new(object, value) == 0);
}

static cell_t PushArrayInt64Value(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	char *val;
	pContext->LocalToString(params[2], &val);

	json_t *value = json_integer(json_strtoint(val, nullptr, 10));

	return (json_array_append_new(object, value) == 0);
}

static cell_t PushArrayNullValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	json_t *value = json_null();

	return (json_array_append_new(object, value) == 0);
}

static cell_t PushArrayStringValue(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	char *val;
	pContext->LocalToString(params[2], &val);

	json_t *value = json_string(val);
	if (value == nullptr)
	{
		return pContext->ThrowNativeError("String value is not valid UTF-8.");
	}

	return (json_array_append_new(object, value) == 0);
}

static cell_t RemoveFromArray(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	int index = params[2];
	if (index < 0)
	{
		return pContext->ThrowNativeError("Array index %d cannot be negative.", index);
	}

	return (json_array_remove(object, index) == 0);
}

static cell_t ClearArray(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	return (json_array_clear(object) == 0);
}

static cell_t ObjectFromString(IPluginContext *pContext, const cell_t *params)
{
	char *buffer;
	pContext->LocalToString(params[1], &buffer);

	size_t flags = static_cast<size_t>(params[2]);

	json_error_t error;
	json_t *object = json_loads(buffer, flags, &error);
	if (object == nullptr)
	{
		pContext->ThrowNativeError("Invalid JSON in line %d, column %d: %s", error.line, error.column, error.text);
		return BAD_HANDLE;
	}

	if (!json_is_object(object))
	{
		json_decref(object);
		pContext->ThrowNativeError("JSON root value is not an object.");
		return BAD_HANDLE;
	}

	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());
	Handle_t hndlObject = handlesys->CreateHandleEx(htJSON, object, &sec, nullptr, &err);
	if (hndlObject == BAD_HANDLE)
	{
		json_decref(object);

		pContext->ThrowNativeError("Could not create object handle (error %d)", err);
		return BAD_HANDLE;
	}

	return hndlObject;
}

static cell_t ObjectFromFile(IPluginContext *pContext, const cell_t *params)
{
	char *path;
	pContext->LocalToString(params[1], &path);

	char realpath[PLATFORM_MAX_PATH];
	if (!ResolveSafeGamePath(path, realpath, sizeof(realpath)))
	{
		pContext->ThrowNativeError("Rejected unsafe file path: %s", path);
		return BAD_HANDLE;
	}

	size_t flags = static_cast<size_t>(params[2]);

	json_error_t error;
	json_t *object = json_load_file(realpath, flags, &error);
	if (object == nullptr)
	{
		pContext->ThrowNativeError("Invalid JSON in line %d, column %d: %s", error.line, error.column, error.text);
		return BAD_HANDLE;
	}

	if (!json_is_object(object))
	{
		json_decref(object);
		pContext->ThrowNativeError("JSON root value is not an object.");
		return BAD_HANDLE;
	}

	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());
	Handle_t hndlObject = handlesys->CreateHandleEx(htJSON, object, &sec, nullptr, &err);
	if (hndlObject == BAD_HANDLE)
	{
		json_decref(object);

		pContext->ThrowNativeError("Could not create object handle (error %d)", err);
		return BAD_HANDLE;
	}

	return hndlObject;
}

static cell_t ArrayFromString(IPluginContext *pContext, const cell_t *params)
{
	char *buffer;
	pContext->LocalToString(params[1], &buffer);

	size_t flags = static_cast<size_t>(params[2]);

	json_error_t error;
	json_t *array = json_loads(buffer, flags, &error);
	if (array == nullptr)
	{
		pContext->ThrowNativeError("Invalid JSON in line %d, column %d: %s", error.line, error.column, error.text);
		return BAD_HANDLE;
	}

	if (!json_is_array(array))
	{
		json_decref(array);
		pContext->ThrowNativeError("JSON root value is not an array.");
		return BAD_HANDLE;
	}

	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());
	Handle_t hndlArray = handlesys->CreateHandleEx(htJSON, array, &sec, nullptr, &err);
	if (hndlArray == BAD_HANDLE)
	{
		json_decref(array);

		pContext->ThrowNativeError("Could not create array handle (error %d)", err);
		return BAD_HANDLE;
	}

	return hndlArray;
}

static cell_t ArrayFromFile(IPluginContext *pContext, const cell_t *params)
{
	char *path;
	pContext->LocalToString(params[1], &path);

	char realpath[PLATFORM_MAX_PATH];
	if (!ResolveSafeGamePath(path, realpath, sizeof(realpath)))
	{
		pContext->ThrowNativeError("Rejected unsafe file path: %s", path);
		return BAD_HANDLE;
	}

	size_t flags = static_cast<size_t>(params[2]);

	json_error_t error;
	json_t *array = json_load_file(realpath, flags, &error);
	if (array == nullptr)
	{
		pContext->ThrowNativeError("Invalid JSON in line %d, column %d: %s", error.line, error.column, error.text);
		return BAD_HANDLE;
	}

	if (!json_is_array(array))
	{
		json_decref(array);
		pContext->ThrowNativeError("JSON root value is not an array.");
		return BAD_HANDLE;
	}

	HandleError err;
	HandleSecurity sec(pContext->GetIdentity(), myself->GetIdentity());
	Handle_t hndlArray = handlesys->CreateHandleEx(htJSON, array, &sec, nullptr, &err);
	if (hndlArray == BAD_HANDLE)
	{
		json_decref(array);

		pContext->ThrowNativeError("Could not create array handle (error %d)", err);
		return BAD_HANDLE;
	}

	return hndlArray;
}

static cell_t ToString(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	// params[2] is buffer, params[3] is maxlength, and params[4] is flags
	size_t flags = static_cast<size_t>(params[4]);

	char *result = json_dumps(object, flags);
	if (result == nullptr)
	{
		return 0;
	}

	pContext->StringToLocalUTF8(params[2], params[3], result, nullptr);
	free(result);

	return 1;
}

static cell_t ToFile(IPluginContext *pContext, const cell_t *params)
{
	json_t *object = GetJSONFromHandle(pContext, params[1]);
	if (object == nullptr)
	{
		return 0;
	}

	char *path;
	pContext->LocalToString(params[2], &path);

	char realpath[PLATFORM_MAX_PATH];
	if (!ResolveSafeGamePath(path, realpath, sizeof(realpath)))
	{
		return pContext->ThrowNativeError("Rejected unsafe file path: %s", path);
	}

	// params[2] is path and params[3] is flags
	size_t flags = static_cast<size_t>(params[3]);

	return (json_dump_file(object, realpath, flags) == 0);
}

const sp_nativeinfo_t json_natives[] =
{
	// Objects
	{"JSONObject.JSONObject",			CreateObject},
	{"JSONObject.Size.get",				GetObjectSize},
	{"JSONObject.Get",					GetObjectValue},
	{"JSONObject.GetBool",				GetObjectBoolValue},
	{"JSONObject.GetFloat",				GetObjectFloatValue},
	{"JSONObject.GetInt",				GetObjectIntValue},
	{"JSONObject.GetInt64",				GetObjectInt64Value},
	{"JSONObject.GetString",			GetObjectStringValue},
	{"JSONObject.IsNull",				IsObjectNullValue},
	{"JSONObject.HasKey",				IsObjectKeyValid},
	{"JSONObject.Set",					SetObjectValue},
	{"JSONObject.SetBool",				SetObjectBoolValue},
	{"JSONObject.SetFloat",				SetObjectFloatValue},
	{"JSONObject.SetInt",				SetObjectIntValue},
	{"JSONObject.SetInt64",				SetObjectInt64Value},
	{"JSONObject.SetNull",				SetObjectNullValue},
	{"JSONObject.SetString",			SetObjectStringValue},
	{"JSONObject.Remove",				RemoveFromObject},
	{"JSONObject.Clear",				ClearObject},

	{"JSONObject.Keys",					CreateObjectKeys},
	{"JSONObjectKeys.ReadKey",			ReadObjectKey},

	// Arrays
	{"JSONArray.JSONArray",				CreateArray},
	{"JSONArray.Length.get",			GetArraySize},
	{"JSONArray.Get",					GetArrayValue},
	{"JSONArray.GetBool",				GetArrayBoolValue},
	{"JSONArray.GetFloat",				GetArrayFloatValue},
	{"JSONArray.GetInt",				GetArrayIntValue},
	{"JSONArray.GetInt64",				GetArrayInt64Value},
	{"JSONArray.GetString",				GetArrayStringValue},
	{"JSONArray.IsNull",				IsArrayNullValue},
	{"JSONArray.Set",					SetArrayValue},
	{"JSONArray.SetBool",				SetArrayBoolValue},
	{"JSONArray.SetFloat",				SetArrayFloatValue},
	{"JSONArray.SetInt",				SetArrayIntValue},
	{"JSONArray.SetInt64",				SetArrayInt64Value},
	{"JSONArray.SetNull",				SetArrayNullValue},
	{"JSONArray.SetString",				SetArrayStringValue},
	{"JSONArray.Push",					PushArrayValue},
	{"JSONArray.PushBool",				PushArrayBoolValue},
	{"JSONArray.PushFloat",				PushArrayFloatValue},
	{"JSONArray.PushInt",				PushArrayIntValue},
	{"JSONArray.PushInt64",				PushArrayInt64Value},
	{"JSONArray.PushNull",				PushArrayNullValue},
	{"JSONArray.PushString",			PushArrayStringValue},
	{"JSONArray.Remove",				RemoveFromArray},
	{"JSONArray.Clear",					ClearArray},

		// Decoding
	{"JSONObject.FromString",			ObjectFromString},
	{"JSONObject.FromFile",				ObjectFromFile},
	{"JSONArray.FromString",			ArrayFromString},
	{"JSONArray.FromFile",				ArrayFromFile},

	// Encoding
	{"JSON.ToString",					ToString},
	{"JSON.ToFile",						ToFile},

	{nullptr,								nullptr}
};
