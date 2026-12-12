/* see copyright notice in squirrel.h */
#include <squirrel.h>
#include <math.h>
#include <stdlib.h>
#include <limits.h>
#include <sqstdmath.h>

#ifndef M_PI
#define M_PI (3.14159265358979323846)
#endif

#define SINGLE_ARG_FUNC(_funcname) static SQInteger math_##_funcname(HSQUIRRELVM v){ \
    SQFloat f; \
    sq_getfloat(v,2,&f); \
    sq_pushfloat(v,(SQFloat)_funcname(f)); \
    return 1; \
}

#define TWO_ARGS_FUNC(_funcname) static SQInteger math_##_funcname(HSQUIRRELVM v){ \
    SQFloat p1,p2; \
    sq_getfloat(v,2,&p1); \
    sq_getfloat(v,3,&p2); \
    sq_pushfloat(v,(SQFloat)_funcname(p1,p2)); \
    return 1; \
}

#define SINGLE_ARG_BOOL_FUNC(_funcname) static SQInteger math_##_funcname(HSQUIRRELVM v){ \
    SQFloat f; \
    sq_getfloat(v,2,&f); \
    sq_pushbool(v,_funcname(f) ? SQTrue : SQFalse); \
    return 1; \
}

static SQInteger math_srand(HSQUIRRELVM v)
{
    SQInteger i;
    if(SQ_FAILED(sq_getinteger(v,2,&i)))
        return sq_throwerror(v,_SC("invalid param"));
    srand((unsigned int)i);
    return 0;
}

static SQInteger math_rand(HSQUIRRELVM v)
{
    sq_pushinteger(v,rand());
    return 1;
}

static SQInteger math_abs(HSQUIRRELVM v)
{
    if(sq_gettype(v, 2) == OT_INTEGER) {
        SQInteger n = 0;
        sq_getinteger(v, 2, &n);
        if(n < 0) {
            n = (SQInteger)(0 - (SQUnsignedInteger)n);
        }
        sq_pushinteger(v, n);
        return 1;
    }
    SQFloat f = 0.0;
    sq_getfloat(v, 2, &f);
    sq_pushfloat(v, (SQFloat)fabs(f));
    return 1;
}

static SQInteger math_round(HSQUIRRELVM v)
{
    SQFloat f = 0.0;
    sq_getfloat(v, 2, &f);
    if(sq_gettop(v) <= 2) {
        sq_pushfloat(v, (SQFloat)round(f));
        return 1;
    }
    SQInteger digits = 0;
    sq_getinteger(v, 3, &digits);
    if(!isfinite(f) || digits == 0) {
        sq_pushfloat(v, isfinite(f) ? (SQFloat)round(f) : f);
        return 1;
    }
    if(digits > 0) {
        double scale = pow(10.0, (double)digits);
        if(!isfinite(scale) || scale == 0.0) {
            sq_pushfloat(v, f);
            return 1;
        }
        sq_pushfloat(v, (SQFloat)(round((double)f * scale) / scale));
        return 1;
    }
    double inv = pow(10.0, (double)(-digits));
    if(!isfinite(inv) || inv == 0.0) {
        sq_pushfloat(v, (SQFloat)0.0);
        return 1;
    }
    sq_pushfloat(v, (SQFloat)(round((double)f / inv) * inv));
    return 1;
}

static SQInteger math_min(HSQUIRRELVM v)
{
    SQInteger top = sq_gettop(v);
    bool any_float = false;
    SQInteger best_i = 0;
    SQFloat best_f = 0.0;
    for(SQInteger i = 2; i <= top; ++i) {
        SQObjectType t = sq_gettype(v, i);
        if(t == OT_INTEGER) {
            SQInteger iv = 0;
            sq_getinteger(v, i, &iv);
            if(i == 2) {
                best_i = iv;
            } else if(any_float) {
                SQFloat fv = (SQFloat)iv;
                if(fv < best_f) best_f = fv;
            } else {
                if(iv < best_i) best_i = iv;
            }
        } else if(t == OT_FLOAT) {
            SQFloat fv = 0.0;
            sq_getfloat(v, i, &fv);
            if(isnan(fv)) {
                sq_pushfloat(v, fv);
                return 1;
            }
            if(i == 2) {
                any_float = true;
                best_f = fv;
            } else if(!any_float) {
                any_float = true;
                best_f = (SQFloat)best_i;
                if(fv < best_f) best_f = fv;
            } else {
                if(fv < best_f) best_f = fv;
            }
        } else {
            return sq_throwerror(v, _SC("numeric argument required"));
        }
    }
    if(any_float) sq_pushfloat(v, best_f);
    else sq_pushinteger(v, best_i);
    return 1;
}

static SQInteger math_max(HSQUIRRELVM v)
{
    SQInteger top = sq_gettop(v);
    bool any_float = false;
    SQInteger best_i = 0;
    SQFloat best_f = 0.0;
    for(SQInteger i = 2; i <= top; ++i) {
        SQObjectType t = sq_gettype(v, i);
        if(t == OT_INTEGER) {
            SQInteger iv = 0;
            sq_getinteger(v, i, &iv);
            if(i == 2) {
                best_i = iv;
            } else if(any_float) {
                SQFloat fv = (SQFloat)iv;
                if(fv > best_f) best_f = fv;
            } else {
                if(iv > best_i) best_i = iv;
            }
        } else if(t == OT_FLOAT) {
            SQFloat fv = 0.0;
            sq_getfloat(v, i, &fv);
            if(isnan(fv)) {
                sq_pushfloat(v, fv);
                return 1;
            }
            if(i == 2) {
                any_float = true;
                best_f = fv;
            } else if(!any_float) {
                any_float = true;
                best_f = (SQFloat)best_i;
                if(fv > best_f) best_f = fv;
            } else {
                if(fv > best_f) best_f = fv;
            }
        } else {
            return sq_throwerror(v, _SC("numeric argument required"));
        }
    }
    if(any_float) sq_pushfloat(v, best_f);
    else sq_pushinteger(v, best_i);
    return 1;
}

static SQInteger math_clamp(HSQUIRRELVM v)
{
    if(sq_gettype(v, 2) == OT_INTEGER && sq_gettype(v, 3) == OT_INTEGER && sq_gettype(v, 4) == OT_INTEGER) {
        SQInteger x = 0, lo = 0, hi = 0;
        sq_getinteger(v, 2, &x);
        sq_getinteger(v, 3, &lo);
        sq_getinteger(v, 4, &hi);
        sq_pushinteger(v, x < lo ? lo : (x > hi ? hi : x));
        return 1;
    }
    SQFloat x = 0.0, lo = 0.0, hi = 0.0;
    sq_getfloat(v, 2, &x);
    sq_getfloat(v, 3, &lo);
    sq_getfloat(v, 4, &hi);
    if(isnan(x) || isnan(lo) || isnan(hi)) {
        sq_pushfloat(v, (SQFloat)(x + lo + hi));
        return 1;
    }
    sq_pushfloat(v, x < lo ? lo : (x > hi ? hi : x));
    return 1;
}

static SQInteger math_lerp(HSQUIRRELVM v)
{
    SQFloat a = 0.0, b = 0.0, t = 0.0;
    sq_getfloat(v, 2, &a);
    sq_getfloat(v, 3, &b);
    sq_getfloat(v, 4, &t);
    sq_pushfloat(v, (SQFloat)(a + (b - a) * t));
    return 1;
}

static SQInteger math_sign(HSQUIRRELVM v)
{
    if(sq_gettype(v, 2) == OT_INTEGER) {
        SQInteger n = 0;
        sq_getinteger(v, 2, &n);
        sq_pushinteger(v, n < 0 ? -1 : (n > 0 ? 1 : 0));
        return 1;
    }
    SQFloat f = 0.0;
    sq_getfloat(v, 2, &f);
    if(isnan(f)) {
        sq_pushfloat(v, f);
        return 1;
    }
    sq_pushfloat(v, f < 0.0 ? (SQFloat)-1.0 : (f > 0.0 ? (SQFloat)1.0 : (SQFloat)0.0));
    return 1;
}

static SQInteger math_deg2rad(HSQUIRRELVM v)
{
    SQFloat f = 0.0;
    sq_getfloat(v, 2, &f);
    sq_pushfloat(v, (SQFloat)(f * (M_PI / 180.0)));
    return 1;
}

static SQInteger math_rad2deg(HSQUIRRELVM v)
{
    SQFloat f = 0.0;
    sq_getfloat(v, 2, &f);
    sq_pushfloat(v, (SQFloat)(f * (180.0 / M_PI)));
    return 1;
}

static SQInteger math_wrap(HSQUIRRELVM v)
{
    if(sq_gettype(v, 2) == OT_INTEGER && sq_gettype(v, 3) == OT_INTEGER) {
        SQInteger x = 0, period = 0;
        sq_getinteger(v, 2, &x);
        sq_getinteger(v, 3, &period);
        if(period <= 0) return sq_throwerror(v, _SC("wrap: period must be positive"));
        SQInteger r = x % period;
        if(r < 0) r += period;
        sq_pushinteger(v, r);
        return 1;
    }
    SQFloat x = 0.0, period = 0.0;
    sq_getfloat(v, 2, &x);
    sq_getfloat(v, 3, &period);
    if(isnan(x) || isnan(period)) {
        sq_pushfloat(v, (SQFloat)(x + period));
        return 1;
    }
    if(period <= 0.0) return sq_throwerror(v, _SC("wrap: period must be positive"));
    SQFloat r = (SQFloat)fmod(x, period);
    if(r < 0.0) r += period;
    if(r >= period) r = (SQFloat)0.0;
    sq_pushfloat(v, r);
    return 1;
}

SINGLE_ARG_FUNC(sqrt)
SINGLE_ARG_FUNC(fabs)
SINGLE_ARG_FUNC(sin)
SINGLE_ARG_FUNC(cos)
SINGLE_ARG_FUNC(asin)
SINGLE_ARG_FUNC(acos)
SINGLE_ARG_FUNC(log)
SINGLE_ARG_FUNC(log10)
SINGLE_ARG_FUNC(tan)
SINGLE_ARG_FUNC(atan)
TWO_ARGS_FUNC(atan2)
TWO_ARGS_FUNC(pow)
SINGLE_ARG_FUNC(sinh)
SINGLE_ARG_FUNC(cosh)
SINGLE_ARG_FUNC(tanh)
SINGLE_ARG_FUNC(asinh)
SINGLE_ARG_FUNC(acosh)
SINGLE_ARG_FUNC(atanh)
SINGLE_ARG_FUNC(exp2)
SINGLE_ARG_FUNC(expm1)
SINGLE_ARG_FUNC(log2)
SINGLE_ARG_FUNC(log1p)
SINGLE_ARG_FUNC(cbrt)
TWO_ARGS_FUNC(hypot)
TWO_ARGS_FUNC(fmod)
SINGLE_ARG_FUNC(trunc)
SINGLE_ARG_BOOL_FUNC(isnan)
SINGLE_ARG_BOOL_FUNC(isinf)
SINGLE_ARG_BOOL_FUNC(isfinite)
SINGLE_ARG_FUNC(floor)
SINGLE_ARG_FUNC(ceil)
SINGLE_ARG_FUNC(exp)

#include "../squirrel/sqnativebuiltins.h"
static SQFloat native_sqrt(SQFloat x) { return (SQFloat)sqrt(x); }
static SQFloat native_sin(SQFloat x) { return (SQFloat)sin(x); }
static SQFloat native_cos(SQFloat x) { return (SQFloat)cos(x); }
static SQFloat native_asin(SQFloat x) { return (SQFloat)asin(x); }
static SQFloat native_acos(SQFloat x) { return (SQFloat)acos(x); }
static SQFloat native_log(SQFloat x) { return (SQFloat)log(x); }
static SQFloat native_log10(SQFloat x) { return (SQFloat)log10(x); }
static SQFloat native_tan(SQFloat x) { return (SQFloat)tan(x); }
static SQFloat native_atan(SQFloat x) { return (SQFloat)atan(x); }
static SQFloat native_floor(SQFloat x) { return (SQFloat)floor(x); }
static SQFloat native_ceil(SQFloat x) { return (SQFloat)ceil(x); }
static SQFloat native_exp(SQFloat x) { return (SQFloat)exp(x); }
static SQFloat native_fabs(SQFloat x) { return (SQFloat)fabs(x); }
static SQFloat native_atan2(SQFloat x, SQFloat y) { return (SQFloat)atan2(x, y); }
static SQFloat native_pow(SQFloat x, SQFloat y) { return (SQFloat)pow(x, y); }
static const SQNativeMathSpec native_math_specs[] = {
    {SQ_NATIVE_MATH_NONE, NULL, 0, NULL, NULL},
    {SQ_NATIVE_MATH_SQRT, math_sqrt, 1, native_sqrt, NULL},
    {SQ_NATIVE_MATH_SIN, math_sin, 1, native_sin, NULL},
    {SQ_NATIVE_MATH_COS, math_cos, 1, native_cos, NULL},
    {SQ_NATIVE_MATH_ASIN, math_asin, 1, native_asin, NULL},
    {SQ_NATIVE_MATH_ACOS, math_acos, 1, native_acos, NULL},
    {SQ_NATIVE_MATH_LOG, math_log, 1, native_log, NULL},
    {SQ_NATIVE_MATH_LOG10, math_log10, 1, native_log10, NULL},
    {SQ_NATIVE_MATH_TAN, math_tan, 1, native_tan, NULL},
    {SQ_NATIVE_MATH_ATAN, math_atan, 1, native_atan, NULL},
    {SQ_NATIVE_MATH_FLOOR, math_floor, 1, native_floor, NULL},
    {SQ_NATIVE_MATH_CEIL, math_ceil, 1, native_ceil, NULL},
    {SQ_NATIVE_MATH_EXP, math_exp, 1, native_exp, NULL},
    {SQ_NATIVE_MATH_FABS, math_fabs, 1, native_fabs, NULL},
    {SQ_NATIVE_MATH_ATAN2, math_atan2, 2, NULL, native_atan2},
    {SQ_NATIVE_MATH_POW, math_pow, 2, NULL, native_pow},
};
const SQNativeMathSpec *sq_native_math_spec(SQNativeMathKind kind)
{
    return kind > SQ_NATIVE_MATH_NONE && kind <= SQ_NATIVE_MATH_POW ? &native_math_specs[kind] : NULL;
}
const SQNativeMathSpec *sq_native_math_spec(SQFUNCTION function)
{
    for(const SQNativeMathSpec &spec : native_math_specs) if(spec.function && spec.function == function) return &spec;
    return NULL;
}
int sq_stdmath_extra_kind(SQFUNCTION function)
{
    if(function == math_abs) return 1;
    if(function == math_min) return 2;
    if(function == math_max) return 3;
    if(function == math_clamp) return 4;
    if(function == math_lerp) return 5;
    if(function == math_deg2rad) return 6;
    if(function == math_rad2deg) return 7;
    if(function == math_tanh) return 8;
    if(function == math_hypot) return 9;
    if(function == math_isfinite) return 10;
    if(function == math_isnan) return 11;
    return 0;
}
// Pure numeric evaluators can use the existing scalar leaf-call ABI in both
// interpreter-only and JIT builds. VM arity/type checks still precede this call;
// bound environments and debugger hooks retain the ordinary native frame.
static SQRESULT math_leaf(SQUserPointer context, const void *arguments,
    SQInteger count, SQUnsignedInteger stride, HSQOBJECT *result, const SQChar **error)
{
    const SQNativeMathSpec &spec = *static_cast<const SQNativeMathSpec *>(context);
    if(count != spec.nargs + 1) { *error = _SC("wrong number of parameters"); return SQ_ERROR; }
    SQFloat values[2];
    for(SQInteger i = 0; i < spec.nargs; ++i) {
        const HSQOBJECT &arg = *reinterpret_cast<const HSQOBJECT *>(
            static_cast<const char *>(arguments) + (i + 1) * stride);
        if(arg._type == OT_FLOAT) values[i] = arg._unVal.fFloat;
        else if(arg._type == OT_INTEGER) values[i] = (SQFloat)arg._unVal.nInteger;
        else { *error = _SC("numeric argument required"); return SQ_ERROR; }
    }
    result->_type = OT_FLOAT;
    result->_unVal.fFloat = spec.nargs == 1 ? spec.unary(values[0]) : spec.binary(values[0],values[1]);
    return SQ_OK;
}

bool sq_stdmath_leaf_matches(SQLEAFFUNCTION leaf, SQUserPointer context, const SQNativeMathSpec *spec)
{
    return leaf == math_leaf && context == spec;
}

#define _DECL_FUNC(name,nparams,tycheck) {_SC(#name),math_##name,nparams,tycheck}
static const SQRegFunction mathlib_funcs[] = {
    _DECL_FUNC(sqrt,2,_SC(".n")),
    _DECL_FUNC(sin,2,_SC(".n")),
    _DECL_FUNC(cos,2,_SC(".n")),
    _DECL_FUNC(asin,2,_SC(".n")),
    _DECL_FUNC(acos,2,_SC(".n")),
    _DECL_FUNC(log,2,_SC(".n")),
    _DECL_FUNC(log10,2,_SC(".n")),
    _DECL_FUNC(tan,2,_SC(".n")),
    _DECL_FUNC(atan,2,_SC(".n")),
    _DECL_FUNC(atan2,3,_SC(".nn")),
    _DECL_FUNC(pow,3,_SC(".nn")),
    _DECL_FUNC(sinh,2,_SC(".n")),
    _DECL_FUNC(cosh,2,_SC(".n")),
    _DECL_FUNC(tanh,2,_SC(".n")),
    _DECL_FUNC(asinh,2,_SC(".n")),
    _DECL_FUNC(acosh,2,_SC(".n")),
    _DECL_FUNC(atanh,2,_SC(".n")),
    _DECL_FUNC(exp2,2,_SC(".n")),
    _DECL_FUNC(expm1,2,_SC(".n")),
    _DECL_FUNC(log2,2,_SC(".n")),
    _DECL_FUNC(log1p,2,_SC(".n")),
    _DECL_FUNC(cbrt,2,_SC(".n")),
    _DECL_FUNC(hypot,3,_SC(".nn")),
    _DECL_FUNC(fmod,3,_SC(".nn")),
    _DECL_FUNC(trunc,2,_SC(".n")),
    _DECL_FUNC(round,-2,_SC(".nn")),
    _DECL_FUNC(isnan,2,_SC(".n")),
    _DECL_FUNC(isinf,2,_SC(".n")),
    _DECL_FUNC(isfinite,2,_SC(".n")),
    _DECL_FUNC(floor,2,_SC(".n")),
    _DECL_FUNC(ceil,2,_SC(".n")),
    _DECL_FUNC(exp,2,_SC(".n")),
    _DECL_FUNC(srand,2,_SC(".n")),
    _DECL_FUNC(rand,1,NULL),
    _DECL_FUNC(fabs,2,_SC(".n")),
    _DECL_FUNC(abs,2,_SC(".n")),
    _DECL_FUNC(min,-3,_SC(".nn")),
    _DECL_FUNC(max,-3,_SC(".nn")),
    _DECL_FUNC(clamp,4,_SC(".nnn")),
    _DECL_FUNC(lerp,4,_SC(".nnn")),
    _DECL_FUNC(sign,2,_SC(".n")),
    _DECL_FUNC(deg2rad,2,_SC(".n")),
    _DECL_FUNC(rad2deg,2,_SC(".n")),
    _DECL_FUNC(wrap,3,_SC(".nn")),
    {NULL,(SQFUNCTION)0,0,NULL}
};
#undef _DECL_FUNC

#ifndef M_PI
#define M_PI (3.14159265358979323846)
#endif

#ifndef M_E
#define M_E (2.71828182845904523536)
#endif

#ifndef M_LN2
#define M_LN2 (0.69314718055994530942)
#endif

#ifndef M_LN10
#define M_LN10 (2.30258509299404568402)
#endif

#ifndef M_SQRT2
#define M_SQRT2 (1.41421356237309504880)
#endif

static void sqstd_math_push_float_const(HSQUIRRELVM v, const SQChar *name, SQFloat value)
{
    sq_pushstring(v,name,-1);
    sq_pushfloat(v,value);
    sq_newslot(v,-3,SQFalse);
}

SQRESULT sqstd_register_mathlib(HSQUIRRELVM v)
{
    SQInteger i=0;
    while(mathlib_funcs[i].name!=0) {
        sq_pushstring(v,mathlib_funcs[i].name,-1);
        sq_newclosure(v,mathlib_funcs[i].f,0);
        sq_setparamscheck(v,mathlib_funcs[i].nparamscheck,mathlib_funcs[i].typemask);
        sq_setnativeclosurename(v,-1,mathlib_funcs[i].name);
        const SQNativeMathSpec *spec = sq_native_math_spec(mathlib_funcs[i].f);
        if(spec) sq_setnativeleaf(v,-1,math_leaf,const_cast<SQNativeMathSpec *>(spec));
        sq_newslot(v,-3,SQFalse);
        i++;
    }
    sq_pushstring(v,_SC("RAND_MAX"),-1);
    sq_pushinteger(v,RAND_MAX);
    sq_newslot(v,-3,SQFalse);
    sq_pushstring(v,_SC("PI"),-1);
    sq_pushfloat(v,(SQFloat)M_PI);
    sq_newslot(v,-3,SQFalse);
    sqstd_math_push_float_const(v,_SC("E"),(SQFloat)M_E);
    sqstd_math_push_float_const(v,_SC("TAU"),(SQFloat)(2.0 * M_PI));
    sqstd_math_push_float_const(v,_SC("HALF_PI"),(SQFloat)(M_PI / 2.0));
    sqstd_math_push_float_const(v,_SC("SQRT2"),(SQFloat)M_SQRT2);
    sqstd_math_push_float_const(v,_SC("LN2"),(SQFloat)M_LN2);
    sqstd_math_push_float_const(v,_SC("LN10"),(SQFloat)M_LN10);
    return SQ_OK;
}
