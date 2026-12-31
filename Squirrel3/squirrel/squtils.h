/*  see copyright notice in squirrel.h */
#ifndef _SQUTILS_H_
#define _SQUTILS_H_

void *sq_vm_malloc(SQUnsignedInteger size);
void *sq_vm_realloc(void *p,SQUnsignedInteger oldsize,SQUnsignedInteger size);
void sq_vm_free(void *p,SQUnsignedInteger size);

#define sq_new(__ptr,__type) {__ptr=(__type *)sq_vm_malloc(sizeof(__type));new (__ptr) __type;}
#define sq_delete(__ptr,__type) {__ptr->~__type();sq_vm_free(__ptr,sizeof(__type));}
#define SQ_MALLOC(__size) sq_vm_malloc((__size));
#define SQ_FREE(__ptr,__size) sq_vm_free((__ptr),(__size));
#define SQ_REALLOC(__ptr,__oldsize,__size) sq_vm_realloc((__ptr),(__oldsize),(__size));

#define sq_aligning(v) (((size_t)(v) + (SQ_ALIGNMENT-1)) & (~(SQ_ALIGNMENT-1)))

//sqvector mini vector class, supports objects by value
struct SQHeapStorage {
    void *Take(SQUnsignedInteger bytes) { return sq_vm_malloc(bytes); }
    void Put(void *ptr, SQUnsignedInteger bytes) { sq_vm_free(ptr, bytes); }
};

template<typename T, typename Storage = SQHeapStorage> class sqvector : private Storage
{
public:
    sqvector() : _vals(NULL), _size(0), _allocated(0) {}
    explicit sqvector(const Storage &storage) : Storage(storage), _vals(NULL), _size(0), _allocated(0) {}
    sqvector(const sqvector &v) : Storage(v), _vals(NULL), _size(0), _allocated(0)
    {
        copy(v);
    }
    void copy(const sqvector &v)
    {
        if(_size) {
            resize(0); //destroys all previous stuff
        }
        //resize(v._size);
        if(v._size > _allocated) {
            _realloc(v._size);
        }
        for(SQUnsignedInteger i = 0; i < v._size; i++) {
            new ((void *)&_vals[i]) T(v._vals[i]);
        }
        _size = v._size;
    }
    ~sqvector()
    {
        if(_allocated) {
            for(SQUnsignedInteger i = 0; i < _size; i++)
                _vals[i].~T();
            this->Put(_vals, _allocated * sizeof(T));
        }
    }
    void reserve(SQUnsignedInteger newsize) { if(newsize > _allocated) _realloc(newsize); }
    void resize(SQUnsignedInteger newsize, const T& fill = T())
    {
        if(newsize > _allocated)
            _realloc(newsize);
        if(newsize > _size) {
            while(_size < newsize) {
                new ((void *)&_vals[_size]) T(fill);
                _size++;
            }
        }
        else{
            for(SQUnsignedInteger i = newsize; i < _size; i++) {
                _vals[i].~T();
            }
            _size = newsize;
        }
    }
    void shrinktofit() { if(_size > 4) { _realloc(_size); } }
    T& top() const { return _vals[_size - 1]; }
    inline SQUnsignedInteger size() const { return _size; }
    bool empty() const { return (_size <= 0); }
    inline T &push_back(const T& val = T())
    {
        if(_allocated <= _size)
            _realloc(_size * 2);
        return *(new ((void *)&_vals[_size++]) T(val));
    }
    inline void pop_back()
    {
        _size--; _vals[_size].~T();
    }
    void insert(SQUnsignedInteger idx, const T& val)
    {
        resize(_size + 1);
        for(SQUnsignedInteger i = _size - 1; i > idx; i--) {
            _vals[i] = _vals[i - 1];
        }
        _vals[idx] = val;
    }
    void remove(SQUnsignedInteger idx)
    {
        if(idx < (_size - 1)) {
            for(SQUnsignedInteger i = idx; i < (_size - 1); i++) {
                _vals[i] = _vals[i + 1];
            }
        }
        _size--;
        _vals[_size].~T();
    }
    void swap(sqvector &other) {
        Storage storage = *this;
        static_cast<Storage &>(*this) = other;
        static_cast<Storage &>(other) = storage;
        T *values = _vals;
        SQUnsignedInteger size = _size, allocated = _allocated;
        _vals = other._vals;
        _size = other._size;
        _allocated = other._allocated;
        other._vals = values;
        other._size = size;
        other._allocated = allocated;
    }
    SQUnsignedInteger capacity() { return _allocated; }
    inline T &back() const { return _vals[_size - 1]; }
    inline T& operator[](SQUnsignedInteger pos) const{ return _vals[pos]; }
    static SQInteger RawValuesOffset() { return (SQInteger)(size_t)&(((sqvector *)0)->_vals); }
    static SQInteger RawSizeOffset() { return (SQInteger)(size_t)&(((sqvector *)0)->_size); }
    T* _vals;
private:
    void _realloc(SQUnsignedInteger newsize)
    {
        newsize = (newsize > 0)?newsize:4;
        if(newsize > (~SQUnsignedInteger(0)) / sizeof(T)) {
            abort();
        }
        T *newvals = (T*)this->Take(newsize * sizeof(T));
        SQUnsignedInteger ncopy = _size < newsize ? _size : newsize;
        for(SQUnsignedInteger i = 0; i < ncopy; i++) {
            new ((void *)&newvals[i]) T(_vals[i]);
        }
        for(SQUnsignedInteger i = 0; i < _size; i++) {
            _vals[i].~T();
        }
        if(_allocated) {
            this->Put(_vals, _allocated * sizeof(T));
        }
        _vals = newvals;
        _allocated = newsize;
        _size = ncopy;
    }
    SQUnsignedInteger _size;
    SQUnsignedInteger _allocated;
};

#endif //_SQUTILS_H_
