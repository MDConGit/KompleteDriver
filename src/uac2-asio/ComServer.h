// Licensed under the MIT License
// The small amount of COM support the ASIO DLL needs: object lifetime, aggregation and a class table.

#pragma once

#include <windows.h>
#include <tchar.h>
#include <unknwn.h>

#define CheckPointer(p, ret) \
    {                        \
        if ((p) == nullptr)  \
            return (ret);    \
    }

// Counts live objects, so the DLL knows when it can be unloaded.
class CBaseObject
{
  public:
    CBaseObject() { InterlockedIncrement(&s_objects); }
    CBaseObject(const CBaseObject &) = delete;
    CBaseObject & operator=(const CBaseObject &) = delete;
    static LONG   ObjectsActive() { return InterlockedCompareExchange(&s_objects, 0, 0); }

  protected:
    ~CBaseObject() { InterlockedDecrement(&s_objects); }

  private:
    static inline volatile LONG s_objects = 0;
};

// The object's own reference counting. It has the same function order as IUnknown, so a pointer to it can stand in for one.
struct INonDelegatingUnknown
{
    virtual HRESULT STDMETHODCALLTYPE NonDelegatingQueryInterface(_In_ REFIID riid, _Out_ void ** object) = 0;
    virtual ULONG STDMETHODCALLTYPE   NonDelegatingAddRef() = 0;
    virtual ULONG STDMETHODCALLTYPE   NonDelegatingRelease() = 0;
};

inline HRESULT GetInterface(_In_ IUnknown * unknown, _Out_ void ** object)
{
    CheckPointer(object, E_POINTER);
    *object = unknown;
    unknown->AddRef();
    return S_OK;
}

class CUnknown : public INonDelegatingUnknown, public CBaseObject
{
  public:
    CUnknown(_In_opt_ const TCHAR * /* name */, _In_opt_ IUnknown * outer, _In_opt_ HRESULT * /* result */)
        : m_owner((outer != nullptr) ? outer : reinterpret_cast<IUnknown *>(static_cast<INonDelegatingUnknown *>(this)))
    {
    }
    virtual ~CUnknown() = default;

    IUnknown * GetOwner() const { return m_owner; }

    HRESULT STDMETHODCALLTYPE NonDelegatingQueryInterface(_In_ REFIID riid, _Out_ void ** object) override
    {
        CheckPointer(object, E_POINTER);
        if (riid == IID_IUnknown)
        {
            return GetInterface(reinterpret_cast<IUnknown *>(static_cast<INonDelegatingUnknown *>(this)), object);
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE NonDelegatingAddRef() override
    {
        return static_cast<ULONG>(InterlockedIncrement(&m_references));
    }

    ULONG STDMETHODCALLTYPE NonDelegatingRelease() override
    {
        const LONG references = InterlockedDecrement(&m_references);
        if (references == 0)
        {
            delete this;
        }
        return static_cast<ULONG>(references);
    }

  private:
    IUnknown * const m_owner;
    volatile LONG    m_references{0};
};

#define DECLARE_IUNKNOWN                                                                  \
    HRESULT STDMETHODCALLTYPE QueryInterface(_In_ REFIID riid, _Out_ void ** object) override \
    {                                                                                     \
        return GetOwner()->QueryInterface(riid, object);                                  \
    }                                                                                     \
    ULONG STDMETHODCALLTYPE AddRef() override                                             \
    {                                                                                     \
        return GetOwner()->AddRef();                                                      \
    }                                                                                     \
    ULONG STDMETHODCALLTYPE Release() override                                            \
    {                                                                                     \
        return GetOwner()->Release();                                                     \
    }

struct CFactoryTemplate
{
    const WCHAR * Name;
    const CLSID * ClassId;
    CUnknown * (*Create)(_In_ LPUNKNOWN unknown, _In_ HRESULT * result);

    bool       IsClassID(REFCLSID clsid) const { return IsEqualCLSID(*ClassId, clsid) != FALSE; }
    CUnknown * CreateInstance(_In_ LPUNKNOWN unknown, _In_ HRESULT * result) const { return Create(unknown, result); }
};
