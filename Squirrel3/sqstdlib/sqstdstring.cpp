/* see copyright notice in squirrel.h */
#include <squirrel.h>
#include <sqstdstring.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>
#include <assert.h>
#include <stdarg.h>
#include <limits.h>

#define MAX_FORMAT_LEN  20
#define MAX_WFORMAT_LEN 3
#define ADDITIONAL_FORMAT_SPACE 100

static char rex_typetag_sentinel = 0;
static SQUserPointer rex_typetag = &rex_typetag_sentinel;

static SQBool isfmtchr(SQChar ch)
{
    switch(ch) {
    case '-': case '+': case ' ': case '#': case '0': return SQTrue;
    }
    return SQFalse;
}

static SQInteger validate_format(HSQUIRRELVM v, SQChar *fmt, const SQChar *src, SQInteger n,SQInteger &width)
{
    SQChar *dummy;
    SQChar swidth[MAX_WFORMAT_LEN];
    SQInteger wc = 0;
    SQInteger start = n;
    fmt[0] = '%';
    while (isfmtchr(src[n])) n++;
    while (scisdigit(src[n])) {
        swidth[wc] = src[n];
        n++;
        wc++;
        if(wc>=MAX_WFORMAT_LEN)
            return sq_throwerror(v,_SC("width format too long"));
    }
    swidth[wc] = '\0';
    if(wc > 0) {
        width = scstrtol(swidth,&dummy,10);
    }
    else
        width = 0;
    if (src[n] == '.') {
        n++;

        wc = 0;
        while (scisdigit(src[n])) {
            swidth[wc] = src[n];
            n++;
            wc++;
            if(wc>=MAX_WFORMAT_LEN)
                return sq_throwerror(v,_SC("precision format too long"));
        }
        swidth[wc] = '\0';
        if(wc > 0) {
            width += scstrtol(swidth,&dummy,10);

        }
    }
    if (n-start > MAX_FORMAT_LEN - 6)
        return sq_throwerror(v,_SC("format too long"));
    memcpy(&fmt[1],&src[start],((n-start)+1)*sizeof(SQChar));
    fmt[(n-start)+2] = '\0';
    return n;
}

SQRESULT sqstd_format(HSQUIRRELVM v,SQInteger nformatstringidx,SQInteger *outlen,SQChar **output)
{
    const SQChar *format;
    SQChar *dest;
    SQChar fmt[MAX_FORMAT_LEN + 8];
    const SQRESULT res = sq_getstring(v,nformatstringidx,&format);
    if (SQ_FAILED(res)) {
        return res; // propagate the error
    }
    SQInteger format_size = sq_getsize(v,nformatstringidx);
    SQInteger cap = format_size + 2;
    dest = sq_getscratchpad(v, cap * (SQInteger)sizeof(SQChar));
    SQInteger n = 0, i = 0, nparam = nformatstringidx+1, w = 0;
    auto ensure_cap = [&](SQInteger needed) -> bool {
        if(needed <= cap) return true;
        if(needed > INT_MAX / (SQInteger)sizeof(SQChar)) return false;
        cap = needed;
        dest = sq_getscratchpad(v, cap * (SQInteger)sizeof(SQChar));
        return dest != NULL;
    };
    while(n < format_size)
    {
        if(format[n] != '%') {
            if(!ensure_cap(i + 2)) return sq_throwerror(v, _SC("format buffer overflow"));
            dest[i++] = format[n];
            n++;
        }
        else if(n + 1 < format_size && format[n+1] == '%') { //handles %%
            if(!ensure_cap(i + 2)) return sq_throwerror(v, _SC("format buffer overflow"));
            dest[i++] = '%';
            n += 2;
        }
        else {
            n++;
            if( nparam > sq_gettop(v) )
                return sq_throwerror(v,_SC("not enough parameters for the given format string"));
            n = validate_format(v,fmt,format,n,w);
            if(n < 0) return -1;
            SQInteger addlen = 0;
            SQInteger valtype = 0;
            const SQChar *ts = NULL;
            SQInteger ti = 0;
            SQFloat tf = 0;
            switch(format[n]) {
            case 's':
                if(SQ_FAILED(sq_getstring(v,nparam,&ts)))
                    return sq_throwerror(v,_SC("string expected for the specified format"));
                addlen = sq_getsize(v,nparam) + w + 1;
                valtype = 's';
                break;
            case 'i': case 'd': case 'o': case 'u':  case 'x':  case 'X':
#ifdef _SQ64
                {
                size_t flen = scstrlen(fmt);
                SQInteger fpos = flen - 1;
                SQChar f = fmt[fpos];
                const SQChar *prec = (const SQChar *)_PRINT_INT_PREC;
                while(*prec != _SC('\0')) {
                    fmt[fpos++] = *prec++;
                }
                fmt[fpos++] = f;
                fmt[fpos++] = _SC('\0');
                }
#endif
            case 'c':
                if(SQ_FAILED(sq_getinteger(v,nparam,&ti)))
                    return sq_throwerror(v,_SC("integer expected for the specified format"));
                addlen = ADDITIONAL_FORMAT_SPACE + w + 1;
                valtype = 'i';
                break;
            case 'f': case 'g': case 'G': case 'e':  case 'E':
                if(SQ_FAILED(sq_getfloat(v,nparam,&tf)))
                    return sq_throwerror(v,_SC("float expected for the specified format"));
                addlen = ADDITIONAL_FORMAT_SPACE + w + 1;
                valtype = 'f';
                break;
            default:
                return sq_throwerror(v,_SC("invalid format"));
            }
            n++;
            if(!ensure_cap(i + addlen + 1)) return sq_throwerror(v, _SC("format buffer overflow"));
            for(;;) {
                SQInteger rem = cap - i;
                int written = 0;
                switch(valtype) {
                case 's': written = scsprintf(&dest[i], rem, fmt, ts); break;
                case 'i': written = scsprintf(&dest[i], rem, fmt, ti); break;
                case 'f': written = scsprintf(&dest[i], rem, fmt, tf); break;
                }
                if(written < 0) return sq_throwerror(v, _SC("format error"));
                if(written < rem) {
                    i += written;
                    break;
                }
                if(!ensure_cap(i + written + 1)) return sq_throwerror(v, _SC("format buffer overflow"));
            }
            nparam ++;
        }
    }
    if(!ensure_cap(i + 1)) return sq_throwerror(v, _SC("format buffer overflow"));
    *outlen = i;
    dest[i] = '\0';
    *output = dest;
    return SQ_OK;
}

void sqstd_pushstringf(HSQUIRRELVM v,const SQChar *s,...)
{
    SQInteger n=256;
    va_list args;
begin:
    va_start(args,s);
    SQChar *b=sq_getscratchpad(v,n * (SQInteger)sizeof(SQChar));
    SQInteger r=scvsprintf(b,n,s,args);
    va_end(args);
    if (r>=n) {
        n=r+1;//required+null
        goto begin;
    } else if (r<0) {
        sq_pushnull(v);
    } else {
        sq_pushstring(v,b,r);
    }
}

static SQInteger _string_printf(HSQUIRRELVM v)
{
    SQChar *dest = NULL;
    SQInteger length = 0;
    if(SQ_FAILED(sqstd_format(v,2,&length,&dest)))
        return -1;

    SQPRINTFUNCTION printfunc = sq_getprintfunc(v);
    if(printfunc) printfunc(v,_SC("%s"),dest);

    return 0;
}

static SQInteger _string_format(HSQUIRRELVM v)
{
    SQChar *dest = NULL;
    SQInteger length = 0;
    if(SQ_FAILED(sqstd_format(v,2,&length,&dest)))
        return -1;
    sq_pushstring(v,dest,length);
    return 1;
}

static bool __strip_match(SQChar ch, const SQChar *chars, SQInteger chars_len)
{
    if(!chars) return scisspace(ch) != 0;
    for(SQInteger i = 0; i < chars_len; ++i) {
        if(chars[i] == ch) return true;
    }
    return false;
}

static void __strip_l(const SQChar *str, SQInteger len, const SQChar *chars, SQInteger chars_len, const SQChar **start)
{
    SQInteger i = 0;
    while(i < len && __strip_match(str[i], chars, chars_len)) { i++; }
    *start = str + i;
}

static void __strip_r(const SQChar *str, SQInteger len, const SQChar *chars, SQInteger chars_len, const SQChar **end)
{
    SQInteger i = len;
    while(i > 0 && __strip_match(str[i - 1], chars, chars_len)) { i--; }
    *end = str + i;
}

static SQInteger _string_strip(HSQUIRRELVM v)
{
    const SQChar *str, *start, *end;
    const SQChar *chars = NULL;
    SQInteger len = 0, chars_len = 0;
    sq_getstringandsize(v, 2, &str, &len);
    if(sq_gettop(v) > 2) {
        sq_getstringandsize(v, 3, &chars, &chars_len);
    }
    __strip_l(str, len, chars, chars_len, &start);
    __strip_r(str, len, chars, chars_len, &end);
    if(end < start) end = start;
    sq_pushstring(v, start, end - start);
    return 1;
}

static SQInteger _string_lstrip(HSQUIRRELVM v)
{
    const SQChar *str, *start;
    const SQChar *chars = NULL;
    SQInteger len = 0, chars_len = 0;
    sq_getstringandsize(v, 2, &str, &len);
    if(sq_gettop(v) > 2) {
        sq_getstringandsize(v, 3, &chars, &chars_len);
    }
    __strip_l(str, len, chars, chars_len, &start);
    sq_pushstring(v, start, (str + len) - start);
    return 1;
}

static SQInteger _string_rstrip(HSQUIRRELVM v)
{
    const SQChar *str, *end;
    const SQChar *chars = NULL;
    SQInteger len = 0, chars_len = 0;
    sq_getstringandsize(v, 2, &str, &len);
    if(sq_gettop(v) > 2) {
        sq_getstringandsize(v, 3, &chars, &chars_len);
    }
    __strip_r(str, len, chars, chars_len, &end);
    sq_pushstring(v, str, end - str);
    return 1;
}

static SQInteger _string_split(HSQUIRRELVM v)
{
    const SQChar *str,*seps;
    SQInteger sepsize;
    SQBool skipempty = SQFalse;
    sq_getstring(v,2,&str);
    sq_getstringandsize(v,3,&seps,&sepsize);
    if(sepsize == 0) return sq_throwerror(v,_SC("empty separators string"));
    if(sq_gettop(v)>3) {
        sq_getbool(v,4,&skipempty);
    }
    if(sepsize == 1 && seps[0] != _SC('\0')) {
        extern SQInteger sq_internal_split_single_char(HSQUIRRELVM v, const SQChar *str, SQChar sep0, SQBool skipempty);
        return sq_internal_split_single_char(v, str, seps[0], skipempty);
    }
    const SQChar *start = str;
    sq_newarray(v,0);
    const SQChar *end = str;
    while(*end != '\0')
    {
        SQChar cur = *end;
        for(SQInteger i = 0; i < sepsize; i++)
        {
            if(cur == seps[i])
            {
                if(!skipempty || (end != start)) {
                    sq_pushstring(v,start,end-start);
                    sq_arrayappend(v,-2);
                }
                start = end + 1;
                break;
            }
        }
        end++;
    }
    if(end != start)
    {
        sq_pushstring(v,start,end-start);
        sq_arrayappend(v,-2);
    }
    return 1;
}

SQFUNCTION sq_std_string_split_fn() { return _string_split; }

static SQInteger _string_escape(HSQUIRRELVM v)
{
    const SQChar *str;
    SQChar *dest,*resstr;
    SQInteger size;
    sq_getstring(v,2,&str);
    size = sq_getsize(v,2);
    if(size == 0) {
        sq_push(v,2);
        return 1;
    }
#ifdef SQUNICODE
#if WCHAR_SIZE == 2
    const SQChar *escpat = _SC("\\x%04x");
    const SQInteger maxescsize = 6;
#else //WCHAR_SIZE == 4
    const SQChar *escpat = _SC("\\x%08x");
    const SQInteger maxescsize = 10;
#endif
#else
    const SQChar *escpat = _SC("\\x%02x");
    const SQInteger maxescsize = 4;
#endif
    if(size < 0 || size > (INT_MAX - 1) / (maxescsize * (SQInteger)sizeof(SQChar))) {
        return sq_throwerror(v, _SC("string too large to escape"));
    }
    SQInteger destcharsize = (size * maxescsize) + 1; //assumes every char could be escaped + NUL
    resstr = dest = (SQChar *)sq_getscratchpad(v, destcharsize * (SQInteger)sizeof(SQChar));
    SQChar c;
    SQChar escch;
    SQInteger escaped = 0;
    for(SQInteger n = 0; n < size; n++){
        c = *str++;
        escch = 0;
        if(scisprint(c) || c == 0) {
            switch(c) {
            case '\a': escch = 'a'; break;
            case '\b': escch = 'b'; break;
            case '\t': escch = 't'; break;
            case '\n': escch = 'n'; break;
            case '\v': escch = 'v'; break;
            case '\f': escch = 'f'; break;
            case '\r': escch = 'r'; break;
            case '\\': escch = '\\'; break;
            case '\"': escch = '\"'; break;
            case '\'': escch = '\''; break;
            case 0: escch = '0'; break;
            }
            if(escch) {
                *dest++ = '\\';
                *dest++ = escch;
                escaped++;
            }
            else {
                *dest++ = c;
            }
        }
        else {
            SQInteger rem = destcharsize - (SQInteger)(dest - resstr);
#ifdef SQUNICODE
            unsigned int uc = (unsigned int)c;
#else
            unsigned int uc = (unsigned int)(unsigned char)c;
#endif
            int written = scsprintf(dest, rem, escpat, uc);
            if(written > 0 && written < rem) dest += written;
            escaped++;
        }
    }

    if(escaped) {
        sq_pushstring(v,resstr,dest - resstr);
    }
    else {
        sq_push(v,2); //nothing escaped
    }
    return 1;
}

static SQInteger _string_startswith(HSQUIRRELVM v)
{
    const SQChar *str,*cmp;
    sq_getstring(v,2,&str);
    sq_getstring(v,3,&cmp);
    SQInteger len = sq_getsize(v,2);
    SQInteger cmplen = sq_getsize(v,3);
    SQBool ret = SQFalse;
    if(cmplen <= len) {
        ret = memcmp(str,cmp,sq_rsl(cmplen)) == 0 ? SQTrue : SQFalse;
    }
    sq_pushbool(v,ret);
    return 1;
}

static SQInteger _string_endswith(HSQUIRRELVM v)
{
    const SQChar *str,*cmp;
    sq_getstring(v,2,&str);
    sq_getstring(v,3,&cmp);
    SQInteger len = sq_getsize(v,2);
    SQInteger cmplen = sq_getsize(v,3);
    SQBool ret = SQFalse;
    if(cmplen <= len) {
        ret = memcmp(&str[len - cmplen],cmp,sq_rsl(cmplen)) == 0 ? SQTrue : SQFalse;
    }
    sq_pushbool(v,ret);
    return 1;
}

#define SETUP_REX(v) \
    SQRex *self = NULL; \
    if(SQ_FAILED(sq_getinstanceup(v,1,(SQUserPointer *)&self,rex_typetag,SQFalse))) { \
        return sq_throwerror(v,_SC("invalid type tag")); \
    } \
    if(!self) { \
        return sq_throwerror(v,_SC("invalid regexp object")); \
    }

static SQInteger _rexobj_releasehook(SQUserPointer p, SQInteger SQ_UNUSED_ARG(size))
{
    SQRex *self = ((SQRex *)p);
    sqstd_rex_free(self);
    return 1;
}

static SQInteger _regexp_match(HSQUIRRELVM v)
{
    SETUP_REX(v);
    const SQChar *str;
    sq_getstring(v,2,&str);
    if(sqstd_rex_match(self,str) == SQTrue)
    {
        sq_pushbool(v,SQTrue);
        return 1;
    }
    sq_pushbool(v,SQFalse);
    return 1;
}

static void _addrexmatch(HSQUIRRELVM v,const SQChar *str,const SQChar *begin,const SQChar *end)
{
    sq_newtable(v);
    sq_pushstring(v,_SC("begin"),-1);
    sq_pushinteger(v,begin - str);
    sq_rawset(v,-3);
    sq_pushstring(v,_SC("end"),-1);
    sq_pushinteger(v,end - str);
    sq_rawset(v,-3);
}

static SQInteger _regexp_search(HSQUIRRELVM v)
{
    SETUP_REX(v);
    const SQChar *str,*begin,*end;
    SQInteger len = 0, start = 0;
    sq_getstringandsize(v,2,&str,&len);
    if(sq_gettop(v) > 2) sq_getinteger(v,3,&start);
    if(start < 0 || start > len) return sq_throwerror(v, _SC("start index out of range"));
    if(sqstd_rex_searchrange(self,str+start,str+len,&begin,&end) == SQTrue) {
        _addrexmatch(v,str,begin,end);
        return 1;
    }
    return 0;
}

static SQInteger _regexp_capture(HSQUIRRELVM v)
{
    SETUP_REX(v);
    const SQChar *str,*begin,*end;
    SQInteger len = 0, start = 0;
    sq_getstringandsize(v,2,&str,&len);
    if(sq_gettop(v) > 2) sq_getinteger(v,3,&start);
    if(start < 0 || start > len) return sq_throwerror(v, _SC("start index out of range"));
    if(sqstd_rex_searchrange(self,str+start,str+len,&begin,&end) == SQTrue) {
        SQInteger n = sqstd_rex_getsubexpcount(self);
        SQRexMatch match;
        sq_newarray(v,0);
        for(SQInteger i = 0;i < n; i++) {
            sqstd_rex_getsubexp(self,i,&match);
            if(match.len > 0)
                _addrexmatch(v,str,match.begin,match.begin+match.len);
            else
                _addrexmatch(v,str,str,str); //empty match
            sq_arrayappend(v,-2);
        }
        return 1;
    }
    return 0;
}

static SQInteger _regexp_subexpcount(HSQUIRRELVM v)
{
    SETUP_REX(v);
    sq_pushinteger(v,sqstd_rex_getsubexpcount(self));
    return 1;
}

static SQInteger _regexp_constructor(HSQUIRRELVM v)
{
	SQRex *self = NULL;
	if (SQ_FAILED(sq_getinstanceup(v, 1, (SQUserPointer *)&self, rex_typetag, SQFalse))) {
		return sq_throwerror(v, _SC("invalid type tag"));
	}
	if (self != NULL) {
		return sq_throwerror(v, _SC("invalid regexp object"));
	}
    const SQChar *error,*pattern;
    sq_getstring(v,2,&pattern);
    SQRex *rex = sqstd_rex_compile(pattern,&error);
    if(!rex) return sq_throwerror(v,error);
    sq_setinstanceup(v,1,rex);
    sq_setreleasehook(v,1,_rexobj_releasehook);
    return 0;
}

static SQInteger _regexp__typeof(HSQUIRRELVM v)
{
    sq_pushstring(v,_SC("regexp"),-1);
    return 1;
}

#define _DECL_REX_FUNC(name,nparams,pmask) {_SC(#name),_regexp_##name,nparams,pmask}
static const SQRegFunction rexobj_funcs[]={
    _DECL_REX_FUNC(constructor,2,_SC(".s")),
    _DECL_REX_FUNC(search,-2,_SC("xsn")),
    _DECL_REX_FUNC(match,2,_SC("xs")),
    _DECL_REX_FUNC(capture,-2,_SC("xsn")),
    _DECL_REX_FUNC(subexpcount,1,_SC("x")),
    _DECL_REX_FUNC(_typeof,1,_SC("x")),
    {NULL,(SQFUNCTION)0,0,NULL}
};
#undef _DECL_REX_FUNC

#define _DECL_FUNC(name,nparams,pmask) {_SC(#name),_string_##name,nparams,pmask}
static const SQRegFunction stringlib_funcs[]={
    _DECL_FUNC(format,-2,_SC(".s")),
    _DECL_FUNC(printf,-2,_SC(".s")),
    _DECL_FUNC(strip,-2,_SC(".ss")),
    _DECL_FUNC(lstrip,-2,_SC(".ss")),
    _DECL_FUNC(rstrip,-2,_SC(".ss")),
    _DECL_FUNC(split,-3,_SC(".ssb")),
    _DECL_FUNC(escape,2,_SC(".s")),
    _DECL_FUNC(startswith,3,_SC(".ss")),
    _DECL_FUNC(endswith,3,_SC(".ss")),
    {NULL,(SQFUNCTION)0,0,NULL}
};
#undef _DECL_FUNC


SQInteger sqstd_register_stringlib(HSQUIRRELVM v)
{
    sq_pushstring(v,_SC("regexp"),-1);
    sq_newclass(v,SQFalse);
	rex_typetag = (SQUserPointer)rexobj_funcs;
	sq_settypetag(v, -1, rex_typetag);
    SQInteger i = 0;
    while(rexobj_funcs[i].name != 0) {
        const SQRegFunction &f = rexobj_funcs[i];
        sq_pushstring(v,f.name,-1);
        sq_newclosure(v,f.f,0);
        sq_setparamscheck(v,f.nparamscheck,f.typemask);
        sq_setnativeclosurename(v,-1,f.name);
        sq_newslot(v,-3,SQFalse);
        i++;
    }
    sq_newslot(v,-3,SQFalse);

    i = 0;
    while(stringlib_funcs[i].name!=0)
    {
        sq_pushstring(v,stringlib_funcs[i].name,-1);
        sq_newclosure(v,stringlib_funcs[i].f,0);
        sq_setparamscheck(v,stringlib_funcs[i].nparamscheck,stringlib_funcs[i].typemask);
        sq_setnativeclosurename(v,-1,stringlib_funcs[i].name);
        sq_newslot(v,-3,SQFalse);
        i++;
    }
    return 1;
}
