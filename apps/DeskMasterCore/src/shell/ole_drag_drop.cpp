#include "ole_drag_drop.h"

#include <shellapi.h>
#include <shlobj.h>
#include <wil/com.h>
#include <wil/resource.h>

#include <atomic>
#include <cstring>

namespace deskmaster::shell {

namespace {

UINT GetInternalItemClipboardFormat() noexcept {
    static const UINT fmt = RegisterClipboardFormatW(L"DeskMaster_InternalItemId_v1");
    return fmt;
}

class SimpleDropSource final : public IDropSource {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (ppv == nullptr) {
            return E_POINTER;
        }
        if (riid == IID_IUnknown || riid == IID_IDropSource) {
            *ppv = static_cast<IDropSource*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_ref; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG n = --m_ref;
        if (n == 0) {
            delete this;
        }
        return n;
    }

    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL fEscapePressed, DWORD grfKeyState) override {
        if (fEscapePressed) {
            return DRAGDROP_S_CANCEL;
        }
        if ((grfKeyState & MK_LBUTTON) == 0) {
            return DRAGDROP_S_DROP;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }

private:
    std::atomic<ULONG> m_ref{1};
};

// Lightweight IDataObject wrapping an optional Shell IDataObject (CF_HDROP for external apps)
// plus our internal DeskMaster_InternalItemId_v1 format for zero-file-move inter-fence virtual drags.
class HybridDragDataObject final : public IDataObject {
public:
    HybridDragDataObject(std::string itemId, wil::com_ptr<IDataObject> shellDataObj)
        : m_itemId(std::move(itemId)), m_shellObj(std::move(shellDataObj)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (ppv == nullptr) {
            return E_POINTER;
        }
        if (riid == IID_IUnknown || riid == IID_IDataObject) {
            *ppv = static_cast<IDataObject*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_ref; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG n = --m_ref;
        if (n == 0) {
            delete this;
        }
        return n;
    }

    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* pfe, STGMEDIUM* pmed) override {
        if (pfe == nullptr || pmed == nullptr) {
            return E_INVALIDARG;
        }
        if (pfe->cfFormat == GetInternalItemClipboardFormat() && (pfe->tymed & TYMED_HGLOBAL) != 0) {
            HGLOBAL hg = GlobalAlloc(GHND, m_itemId.size() + 1);
            if (hg == nullptr) {
                return E_OUTOFMEMORY;
            }
            if (auto* ptr = static_cast<char*>(GlobalLock(hg)); ptr != nullptr) {
                std::memcpy(ptr, m_itemId.c_str(), m_itemId.size() + 1);
                GlobalUnlock(hg);
            }
            pmed->tymed = TYMED_HGLOBAL;
            pmed->hGlobal = hg;
            pmed->pUnkForRelease = nullptr;
            return S_OK;
        }
        return m_shellObj ? m_shellObj->GetData(pfe, pmed) : DV_E_FORMATETC;
    }

    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC* pfe, STGMEDIUM* pmed) override {
        return m_shellObj ? m_shellObj->GetDataHere(pfe, pmed) : E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* pfe) override {
        if (pfe == nullptr) {
            return E_INVALIDARG;
        }
        if (pfe->cfFormat == GetInternalItemClipboardFormat() && (pfe->tymed & TYMED_HGLOBAL) != 0) {
            return S_OK;
        }
        return m_shellObj ? m_shellObj->QueryGetData(pfe) : DV_E_FORMATETC;
    }

    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC* in, FORMATETC* out) override {
        return m_shellObj ? m_shellObj->GetCanonicalFormatEtc(in, out) : E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetData(FORMATETC* pfe, STGMEDIUM* pmed, BOOL fRelease) override {
        return m_shellObj ? m_shellObj->SetData(pfe, pmed, fRelease) : E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD dwDirection, IEnumFORMATETC** ppenum) override {
        return m_shellObj ? m_shellObj->EnumFormatEtc(dwDirection, ppenum) : E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC* pfe, DWORD advf, IAdviseSink* sink, DWORD* conn) override {
        return m_shellObj ? m_shellObj->DAdvise(pfe, advf, sink, conn) : OLE_E_ADVISENOTSUPPORTED;
    }

    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD conn) override {
        return m_shellObj ? m_shellObj->DUnadvise(conn) : OLE_E_ADVISENOTSUPPORTED;
    }

    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA** ppenum) override {
        return m_shellObj ? m_shellObj->EnumDAdvise(ppenum) : OLE_E_ADVISENOTSUPPORTED;
    }

private:
    std::atomic<ULONG> m_ref{1};
    std::string m_itemId;
    wil::com_ptr<IDataObject> m_shellObj;
};

class FenceDropTargetImpl final : public IDropTarget {
public:
    explicit FenceDropTargetImpl(FenceDropCallbacks callbacks) : m_callbacks(std::move(callbacks)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (ppv == nullptr) {
            return E_POINTER;
        }
        if (riid == IID_IUnknown || riid == IID_IDropTarget) {
            *ppv = static_cast<IDropTarget*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_ref; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG n = --m_ref;
        if (n == 0) {
            delete this;
        }
        return n;
    }

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* pDataObj, DWORD grfKeyState, POINTL, DWORD* pdwEffect) override {
        m_canAccept = CanAcceptData(pDataObj);
        if (pdwEffect != nullptr) {
            *pdwEffect = ComputeEffect(grfKeyState, *pdwEffect);
        }
        if (m_canAccept && m_callbacks.onHoverChanged) {
            m_callbacks.onHoverChanged(true);
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragOver(DWORD grfKeyState, POINTL, DWORD* pdwEffect) override {
        if (pdwEffect != nullptr) {
            *pdwEffect = ComputeEffect(grfKeyState, *pdwEffect);
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragLeave() override {
        if (m_canAccept && m_callbacks.onHoverChanged) {
            m_callbacks.onHoverChanged(false);
        }
        m_canAccept = false;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Drop(IDataObject* pDataObj, DWORD grfKeyState, POINTL, DWORD* pdwEffect) override {
        if (m_callbacks.onHoverChanged) {
            m_callbacks.onHoverChanged(false);
        }
        const DWORD effect = (pdwEffect != nullptr) ? ComputeEffect(grfKeyState, *pdwEffect) : DROPEFFECT_NONE;
        if (pdwEffect != nullptr) {
            *pdwEffect = effect;
        }
        if (!m_canAccept || pDataObj == nullptr) {
            m_canAccept = false;
            return S_OK;
        }

        DropPayload payload{};
        payload.preferMove = (effect == DROPEFFECT_MOVE);

        // 1. Check internal virtual drag first
        FORMATETC feInternal{static_cast<CLIPFORMAT>(GetInternalItemClipboardFormat()), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM medInternal{};
        if (SUCCEEDED(pDataObj->GetData(&feInternal, &medInternal)) && medInternal.hGlobal != nullptr) {
            if (const auto* str = static_cast<const char*>(GlobalLock(medInternal.hGlobal)); str != nullptr) {
                payload.isInternalVirtualDrag = true;
                payload.internalItemId = str;
                GlobalUnlock(medInternal.hGlobal);
            }
            ReleaseStgMedium(&medInternal);
        }

        // 2. Also read CF_HDROP for external drags or portal transfers
        FORMATETC feDrop{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM medDrop{};
        if (SUCCEEDED(pDataObj->GetData(&feDrop, &medDrop)) && medDrop.hGlobal != nullptr) {
            const auto hDrop = static_cast<HDROP>(medDrop.hGlobal);
            const UINT count = DragQueryFileW(hDrop, 0xFFFFFFFFu, nullptr, 0);
            for (UINT i = 0; i < count; ++i) {
                const UINT len = DragQueryFileW(hDrop, i, nullptr, 0);
                if (len > 0) {
                    std::wstring p(len, L'\0');
                    DragQueryFileW(hDrop, i, p.data(), len + 1);
                    payload.externalFilePaths.push_back(std::move(p));
                }
            }
            ReleaseStgMedium(&medDrop);
        }

        m_canAccept = false;
        if (m_callbacks.onDropped && (payload.isInternalVirtualDrag || !payload.externalFilePaths.empty())) {
            m_callbacks.onDropped(payload);
        }
        return S_OK;
    }

private:
    bool CanAcceptData(IDataObject* obj) const {
        if (obj == nullptr) {
            return false;
        }
        FORMATETC feInternal{static_cast<CLIPFORMAT>(GetInternalItemClipboardFormat()), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        if (SUCCEEDED(obj->QueryGetData(&feInternal))) {
            return true;
        }
        FORMATETC feDrop{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        return SUCCEEDED(obj->QueryGetData(&feDrop));
    }

    DWORD ComputeEffect(DWORD grfKeyState, DWORD allowed) const {
        if (!m_canAccept) {
            return DROPEFFECT_NONE;
        }
        if ((grfKeyState & MK_CONTROL) != 0 && (allowed & DROPEFFECT_COPY) != 0) {
            return DROPEFFECT_COPY;
        }
        if ((allowed & DROPEFFECT_MOVE) != 0) {
            return DROPEFFECT_MOVE;
        }
        if ((allowed & DROPEFFECT_COPY) != 0) {
            return DROPEFFECT_COPY;
        }
        return DROPEFFECT_NONE;
    }

    std::atomic<ULONG> m_ref{1};
    FenceDropCallbacks m_callbacks;
    bool m_canAccept = false;
};

}  // namespace

IDropTarget* CreateFenceDropTarget(FenceDropCallbacks callbacks) {
    return new FenceDropTargetImpl(std::move(callbacks));
}

DWORD StartOutboundItemDrag(
    HWND ownerHwnd,
    const std::string& itemId,
    const std::wstring& canonicalPath,
    bool isVirtualShellItem) {
    wil::com_ptr<IDataObject> shellDataObj;
    if (!isVirtualShellItem && !canonicalPath.empty()) {
        PIDLIST_ABSOLUTE fullPidl = nullptr;
        if (SUCCEEDED(SHParseDisplayName(canonicalPath.c_str(), nullptr, &fullPidl, 0, nullptr)) && fullPidl != nullptr) {
            auto freePidl = wil::scope_exit([&] { CoTaskMemFree(fullPidl); });
            wil::com_ptr<IShellFolder> parent;
            PCUITEMID_CHILD child = nullptr;
            if (SUCCEEDED(SHBindToParent(fullPidl, IID_PPV_ARGS(&parent), &child)) && parent && child != nullptr) {
                (void)parent->GetUIObjectOf(
                    ownerHwnd, 1, &child, IID_IDataObject, nullptr, reinterpret_cast<void**>(&shellDataObj));
            }
        }
    }

    wil::com_ptr<IDataObject> dataObj;
    dataObj.attach(new HybridDragDataObject(itemId, std::move(shellDataObj)));

    wil::com_ptr<IDropSource> dropSource;
    dropSource.attach(new SimpleDropSource());

    DWORD effect = DROPEFFECT_NONE;
    (void)DoDragDrop(dataObj.get(), dropSource.get(), DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK, &effect);
    return effect;
}

}  // namespace deskmaster::shell
