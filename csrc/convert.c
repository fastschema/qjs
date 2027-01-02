#include "qjs.h"
#include <stdlib.h>

/*
 * Values that Go reads or creates with one call.
 *
 * A packed value is a list of words with 64 bits. A word is a RawValue, or has one of these
 * tags, which no RawValue has. Keep them in sync with packed.go.
 *
 *   string                       the length, and then the bytes, filled up to a whole word
 *   PACK_ARRAY   elements        and then the elements
 *   PACK_OBJECT  properties      and then the keys and the values
 *   PACK_ID                      the ID of a Go value in the next word, and then the object
 *   PACK_KEY     index           a key that was there before. Other keys are strings.
 *   PACK_MORE    one of MORE_*
 */
#define PACK_ARRAY (-5)
#define PACK_OBJECT (-4)
#define PACK_ID (-3)
#define PACK_KEY (-2)
#define PACK_MORE 5

enum
{
  MORE_END,  /* the end of an array or an object from Go, which do not have their size */
  MORE_DATE, /* and then the time as a double */
  MORE_BYTES, /* and then the length and the bytes of an ArrayBuffer */
  MORE_VALUE, /* and then a RawValue, which can be a string here. Go keeps its reference. */
};

#define WORD(tag, low) ((uint64_t)(uint32_t)(tag) << 32 | (uint32_t)(low))

/*
 * Reading.
 *
 * It never runs a script. When that would be needed, or for a value that is not simple, it
 * gives up, and Go reads the properties one by one.
 */
#define MAX_PACK_DEPTH 64
/* The garbage collector of Go waits while a value is read, so there is a limit. */
#define MAX_PACK_SIZE (256 * 1024)
#define PACK_KEYS 64

typedef struct
{
  uint8_t *data;
  size_t size, capacity;
  /* The position of the last value that Go must convert itself, or 0. */
  uint64_t last_live;
  /* The keys that Go has got, at the place that the atom gives. */
  JSAtom atoms[PACK_KEYS];
  uint32_t indexes[PACK_KEYS];
  uint32_t key_count;
  uint64_t first[256];
} packer;

_Static_assert(sizeof(((packer *)0)->first) <= TEXT_SIZE, "a short result must fit into the text");

static bool pack_space(packer *p, size_t more)
{
  if (more > MAX_PACK_SIZE || p->size + more > MAX_PACK_SIZE)
    return false;
  if (p->size + more <= p->capacity)
    return true;

  size_t capacity = p->capacity * 2;
  while (capacity < p->size + more)
    capacity *= 2;
  bool is_first = p->data == (uint8_t *)p->first;
  uint8_t *data = realloc(is_first ? NULL : p->data, capacity);
  if (!data)
    return false;
  if (is_first)
    memcpy(data, p->first, p->size);
  p->data = data;
  p->capacity = capacity;
  return true;
}

static bool pack_word(packer *p, uint64_t word)
{
  if (!pack_space(p, sizeof(word)))
    return false;
  memcpy(p->data + p->size, &word, sizeof(word));
  p->size += sizeof(word);
  return true;
}

/* Frees the string. */
static bool pack_string(JSContext *ctx, packer *p, const char *str, size_t len)
{
  size_t size = (len + 7) & ~(size_t)7;
  bool result = str && pack_space(p, sizeof(uint64_t) + size);
  if (result)
  {
    pack_word(p, WORD(JS_TAG_STRING, len));
    if (size)
      memset(p->data + p->size + size - 8, 0, 8);
    memcpy(p->data + p->size, str, len);
    p->size += size;
  }
  JS_FreeCString(ctx, str);
  return result;
}

static bool pack_key(JSContext *ctx, packer *p, JSAtom atom)
{
  uint32_t place = atom % PACK_KEYS;
  if (p->atoms[place] == atom)
    return pack_word(p, WORD(PACK_KEY, p->indexes[place]));

  size_t len;
  const char *str = JS_AtomToCStringLen(ctx, &len, atom);
  if (!pack_string(ctx, p, str, len))
    return false;
  p->atoms[place] = atom;
  p->indexes[place] = p->key_count++;
  return true;
}

/* Go gets a reference to the value, when all is done. The positions are a list. */
static bool pack_live(packer *p, JSValueConst val)
{
  uint64_t position = p->size;
  if (!pack_word(p, to_raw(val)) || !pack_word(p, p->last_live))
    return false;
  p->last_live = position;
  return true;
}

/* Reads an own property that is not a getter. */
static bool get_data_property(JSContext *ctx, JSValueConst obj, JSAtom atom, JSValue *val)
{
  JSPropertyDescriptor desc;
  if (JS_GetOwnProperty(ctx, &desc, obj, atom) <= 0)
    return false;
  if (desc.flags & JS_PROP_GETSET)
  {
    JS_FreeValue(ctx, desc.getter);
    JS_FreeValue(ctx, desc.setter);
    return false;
  }
  *val = desc.value;
  return true;
}

static bool pack_value(JSContext *ctx, packer *p, JSValueConst val, int depth);

/* Returns the number of elements that could be read. Nothing can be added after an element that
 * could not. */
static uint32_t pack_elements(JSContext *ctx, packer *p, JSValueConst arr, uint32_t start, uint32_t end, int depth)
{
  uint32_t i;
  for (i = start; i < end; i++)
  {
    JSValue val;
    JSAtom atom = JS_NewAtomUInt32(ctx, i);
    bool found = get_data_property(ctx, arr, atom, &val);
    JS_FreeAtom(ctx, atom);
    if (!found)
      break;

    size_t size = p->size;
    uint64_t last_live = p->last_live;
    uint32_t key_count = p->key_count;
    bool result = pack_value(ctx, p, val, depth);
    JS_FreeValue(ctx, val);
    if (!result)
    {
      /* Go does not get this element and its keys. */
      p->size = size;
      p->last_live = last_live;
      p->key_count = key_count;
      break;
    }
  }
  return i - start;
}

static bool pack_array(JSContext *ctx, packer *p, JSValueConst arr, int depth)
{
  int64_t length;
  if (JS_GetLength(ctx, arr, &length) < 0 || length > MAX_PACK_SIZE / (int)sizeof(uint64_t))
    return false;
  return pack_word(p, WORD(PACK_ARRAY, length)) &&
         pack_elements(ctx, p, arr, 0, (uint32_t)length, depth + 1) == length;
}

static bool pack_object(JSContext *ctx, packer *p, JSValueConst obj, int depth)
{
  JSPropertyEnum *properties;
  uint32_t count, i;
  if (JS_GetOwnPropertyNames(ctx, &properties, &count, obj, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0)
    return false;

  bool result = pack_word(p, WORD(PACK_OBJECT, count));
  for (i = 0; result && i < count; i++)
  {
    JSValue val;
    result = get_data_property(ctx, obj, properties[i].atom, &val);
    if (result)
    {
      result = pack_key(ctx, p, properties[i].atom) && pack_value(ctx, p, val, depth + 1);
      JS_FreeValue(ctx, val);
    }
  }
  JS_FreePropertyEnum(ctx, properties, count);
  return result;
}

static bool pack_value(JSContext *ctx, packer *p, JSValueConst val, int depth)
{
  size_t len;
  const char *str;

  switch (JS_VALUE_GET_NORM_TAG(val))
  {
  case JS_TAG_UNDEFINED:
  case JS_TAG_NULL:
  case JS_TAG_BOOL:
  case JS_TAG_INT:
  case JS_TAG_FLOAT64:
    return pack_word(p, to_raw(val));
  case JS_TAG_STRING:
  case JS_TAG_STRING_ROPE:
    str = JS_ToCStringLen(ctx, &len, val);
    return pack_string(ctx, p, str, len);
  case JS_TAG_BIG_INT:
  case JS_TAG_SHORT_BIG_INT:
    return pack_live(p, val);
  case JS_TAG_OBJECT:
    break;
  default:
    return false;
  }

  if (depth >= MAX_PACK_DEPTH || JS_IsProxy(val) || JS_IsError(val))
    return false;

  /* Go uses the original value if the ID is even, see ProxyRegistry. */
  uint64_t id = QJS_GetGoValueID(ctx, val);
  int kind = id && !(id & 1) ? 20 : QJS_GetKind(ctx, val);
  switch (kind)
  {
  case 10: /* a function */
  case 12: /* a Date */
  case 16: /* an ArrayBuffer, and a view of one */
  case 17:
  case 18:
  case 20: /* a value of Go */
    return pack_live(p, val);
  case 8:
  case 11:
    if (id && !(pack_word(p, WORD(PACK_ID, 0)) && pack_word(p, id)))
      return false;
    return kind == 8 ? pack_object(ctx, p, val, depth) : pack_array(ctx, p, val, depth);
  default:
    return false;
  }
}

/* Packs an object, or the elements of an array from start. Returns the address of the result and
 * its size, or 0. The result starts with these words:
 *
 *   the position of the last live value, which refers to the one before it, or 0
 *   the length of the array and the number of elements that are there, or -1 for an object
 *   the ID of the array
 *
 * Go must free the memory with the address in *memory. */
uint64_t qjs_pack(JSContext *ctx, JSValueConst val, uint32_t start, uint64_t *memory)
{
  packer pack, *p = &pack;
  uint64_t count = ~UINT64_C(0), id = 0;
  bool done;

  *memory = 0;
  /* An exception of a Go function that is not finished must stay. */
  if (qjs_stack_short(ctx) || JS_HasException(ctx))
    return 0;
  p->data = (uint8_t *)p->first;
  p->capacity = sizeof(p->first);
  p->size = 3 * sizeof(uint64_t);
  p->last_live = p->key_count = 0;
  memset(p->atoms, 0, sizeof(p->atoms));

  if (JS_IsArray(val))
  {
    int64_t length;
    id = QJS_GetGoValueID(ctx, val);
    /* Go uses the original value if the ID is even. */
    done = !(id && !(id & 1)) && JS_GetLength(ctx, val, &length) == 0;
    if (done)
      count = (uint64_t)length << 32 | pack_elements(ctx, p, val, start, (uint32_t)length, 1);
  }
  else
    done = pack_value(ctx, p, val, 0);

  /* It can have failed because there was too little memory. */
  qjs_drop_exception(ctx);
  uint64_t result = 0;
  if (done)
  {
    for (uint64_t live = p->last_live; live; live = *(uint64_t *)(p->data + live + 8))
      JS_DupValue(ctx, from_raw(*(uint64_t *)(p->data + live)));
    ((uint64_t *)p->data)[0] = p->last_live;
    ((uint64_t *)p->data)[1] = count;
    ((uint64_t *)p->data)[2] = id;

    if (p->size > TEXT_SIZE)
    {
      *memory = address_of(p->data);
      return (uint64_t)address_of(p->data) << 32 | p->size;
    }
    memcpy(CONTROL->text, p->data, p->size);
    result = (uint64_t)address_of(CONTROL->text) << 32 | p->size;
  }

  if (p->data != (uint8_t *)p->first)
    free(p->data);
  return result;
}

/*
 * Creating.
 *
 * A property is set as in a script, so a setter of Object.prototype can run.
 */
typedef struct
{
  const uint64_t *next;
  JSAtom *atoms;
  uint32_t atom_count, atom_capacity;
  uint32_t steps;
} unpacker;

static JSValue unpack_value(JSContext *ctx, unpacker *u);

/* The result belongs to u. */
static JSAtom unpack_key(JSContext *ctx, unpacker *u)
{
  uint64_t word = *u->next++;
  if ((int32_t)(word >> 32) == PACK_KEY)
    return u->atoms[(uint32_t)word];

  if (u->atom_count == u->atom_capacity)
  {
    uint32_t capacity = u->atom_capacity ? u->atom_capacity * 2 : 16;
    JSAtom *atoms = realloc(u->atoms, capacity * sizeof(*atoms));
    if (!atoms)
      return JS_ATOM_NULL;
    u->atoms = atoms;
    u->atom_capacity = capacity;
  }

  size_t len = (uint32_t)word;
  JSAtom atom = JS_NewAtomLen(ctx, (const char *)u->next, len);
  u->next += (len + 7) / 8;
  if (atom != JS_ATOM_NULL)
    u->atoms[u->atom_count++] = atom;
  return atom;
}

static JSValue unpack_object(JSContext *ctx, unpacker *u)
{
  JSValue obj = JS_NewObject(ctx);
  if (JS_IsException(obj))
    return obj;

  while (*u->next != WORD(PACK_MORE, MORE_END))
  {
    JSAtom atom = unpack_key(ctx, u);
    JSValue val = atom == JS_ATOM_NULL ? JS_EXCEPTION : unpack_value(ctx, u);
    if (JS_IsException(val))
    {
      JS_FreeValue(ctx, obj);
      return val;
    }
    /* The exception of a setter stays, as after QJS_SetPropertyStrLen. */
    JS_SetProperty(ctx, obj, atom, val);
  }
  u->next++;
  return obj;
}

static JSValue unpack_array(JSContext *ctx, unpacker *u)
{
  JSValue arr = JS_NewArray(ctx);
  if (JS_IsException(arr))
    return arr;

  for (uint32_t i = 0; *u->next != WORD(PACK_MORE, MORE_END); i++)
  {
    JSValue val = unpack_value(ctx, u);
    if (JS_IsException(val))
    {
      JS_FreeValue(ctx, arr);
      return val;
    }
    JS_SetPropertyUint32(ctx, arr, i, val);
  }
  u->next++;
  return arr;
}

static JSValue unpack_more(JSContext *ctx, unpacker *u, uint32_t kind)
{
  uint64_t word = *u->next++;
  if (kind == MORE_DATE)
    return JS_NewDate(ctx, (union { uint64_t bits; double number; }){word}.number);
  if (kind == MORE_VALUE)
    return JS_DupValue(ctx, from_raw(word));

  const uint8_t *bytes = (const uint8_t *)u->next;
  u->next += (word + 7) / 8;
  return JS_NewArrayBufferCopy(ctx, bytes, word);
}

static JSValue unpack_value(JSContext *ctx, unpacker *u)
{
  /* The garbage collector of Go must not wait for long. */
  if (++u->steps % 4096 == 0)
    host(HOST_YIELD, 0, 0, 0, 0);

  uint64_t word = *u->next++, id = 0;
  if ((int32_t)(word >> 32) == PACK_ID)
  {
    id = *u->next++;
    word = *u->next++;
  }

  JSValue val;
  uint32_t low = (uint32_t)word;
  switch ((int32_t)(word >> 32))
  {
  case JS_TAG_STRING:
    val = JS_NewStringLen(ctx, (const char *)u->next, low);
    u->next += ((size_t)low + 7) / 8;
    break;
  case PACK_ARRAY:
    val = unpack_array(ctx, u);
    break;
  case PACK_OBJECT:
    val = unpack_object(ctx, u);
    break;
  case PACK_MORE:
    val = unpack_more(ctx, u, low);
    break;
  default: /* a number, a boolean, null or undefined */
    val = from_raw(word);
  }

  if (id && !JS_IsException(val))
    QJS_AttachGoValue(ctx, val, id);
  return val;
}

/* Creates a packed value. A setter can run a script that uses the text of control, so a value in
 * it is copied. */
JSValue qjs_unpack(JSContext *ctx, const uint64_t *data, size_t size)
{
  uint64_t copy[TEXT_SIZE / 8];
  if (qjs_stack_short(ctx) || JS_HasException(ctx))
    return JS_EXCEPTION;
  if ((const char *)data == CONTROL->text)
    data = memcpy(copy, data, size);

  unpacker unpack = {.next = data};
  JSValue val = unpack_value(ctx, &unpack);
  if (JS_IsException(val))
    qjs_drop_exception(ctx);
  for (uint32_t i = 0; i < unpack.atom_count; i++)
    JS_FreeAtom(ctx, unpack.atoms[i]);
  free(unpack.atoms);
  return val;
}

/*
 * Strings.
 */

/* Returns the address and the length of a string for Go, or 0 if str is NULL. Go can use it until
 * the next call. It must free the C string with the address in *memory, if there is one. */
uint64_t qjs_text(JSContext *ctx, const char *str, size_t len, uint64_t *memory)
{
  *memory = 0;
  if (!str)
    return 0;
  if (len <= TEXT_SIZE)
  {
    memcpy(CONTROL->text, str, len);
    JS_FreeCString(ctx, str);
    return (uint64_t)address_of(CONTROL->text) << 32 | len;
  }
  *memory = address_of(str);
  return (uint64_t)address_of(str) << 32 | len;
}
