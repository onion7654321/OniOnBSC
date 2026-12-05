#pragma once

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>
#include <ole2.h>
#include <shellapi.h>

#include <atomic>
#include <filesystem>
#include <functional>

namespace onion {
class WindowsFileDrop {
    using DropCallback = std::function<bool(const std::filesystem::path&)>;
    using HoverCallback = std::function<void(bool)>;

    struct Target final : IDropTarget {
        std::atomic<ULONG> refs{1};
        DropCallback onFile;
        HoverCallback highlight;
        bool canDrop = false;

        Target(DropCallback drop, HoverCallback hover) : onFile(std::move(drop)), highlight(std::move(hover)) {}
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** result) override {
            if (!result)
                return E_POINTER;
            *result = nullptr;
            if (!IsEqualIID(id, IID_IUnknown) && !IsEqualIID(id, IID_IDropTarget))
                return E_NOINTERFACE;
            *result = static_cast<IDropTarget*>(this);
            AddRef();
            return S_OK;
        }
        ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
        ULONG STDMETHODCALLTYPE Release() override {
            const auto remaining = --refs;
            if (!remaining)
                delete this;
            return remaining;
        }
        bool load(HDROP files) const {
            if (!onFile || !files || DragQueryFileW(files, 0xffffffff, nullptr, 0) == 0)
                return false;
            const auto length = DragQueryFileW(files, 0, nullptr, 0);
            if (!length)
                return false;
            std::wstring path(size_t(length) + 1, L'\0');
            if (!DragQueryFileW(files, 0, path.data(), UINT(path.size())))
                return false;
            path.resize(length);
            return onFile(std::filesystem::path(path));
        }
        static FORMATETC fileFormat() { return {CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}; }
        HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD, POINTL, DWORD* effect) override {
            auto format = fileFormat();
            canDrop = onFile && data && data->QueryGetData(&format) == S_OK;
            return DragOver(0, {}, effect);
        }
        HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL, DWORD* effect) override {
            if (!effect)
                return E_POINTER;
            *effect = canDrop ? *effect & DROPEFFECT_COPY : DROPEFFECT_NONE;
            if (highlight)
                highlight(*effect == DROPEFFECT_COPY);
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE DragLeave() override {
            canDrop = false;
            if (highlight)
                highlight(false);
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD, POINTL, DWORD* effect) override {
            if (!effect)
                return E_POINTER;
            auto format = fileFormat();
            STGMEDIUM media{};
            bool loaded = false;
            if (onFile && data && (*effect & DROPEFFECT_COPY) && data->GetData(&format, &media) == S_OK) {
                if (media.tymed == TYMED_HGLOBAL)
                    loaded = load(reinterpret_cast<HDROP>(media.hGlobal));
                ReleaseStgMedium(&media);
            }
            *effect = loaded ? DROPEFFECT_COPY : DROPEFFECT_NONE;
            DragLeave();
            return S_OK;
        }
    };
    HWND window = nullptr;
    Target* target = nullptr;
    bool initializedOle = false, registered = false, subclassed = false;

    static LRESULT CALLBACK fileMessage(HWND hwnd, UINT message, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR tag) {
        if (message == WM_DROPFILES) {
            const auto files = reinterpret_cast<HDROP>(w);
            static_cast<Target*>(reinterpret_cast<void*>(tag))->load(files);
            DragFinish(files);
            return 0;
        }
        return DefSubclassProc(hwnd, message, w, l);
    }

  public:
    ~WindowsFileDrop() { detach(); }
    bool attached() const { return window != nullptr; }
    void attach(HWND hwnd, DropCallback drop, HoverCallback hover) {
        if (!hwnd || window)
            return;
        window = hwnd;
        target = new Target(std::move(drop), std::move(hover));
        initializedOle = SUCCEEDED(OleInitialize(nullptr));
        registered = initializedOle && SUCCEEDED(RegisterDragDrop(window, target));
        if (!registered) {
            subclassed = SetWindowSubclass(window, fileMessage, 1, reinterpret_cast<DWORD_PTR>(target)) != FALSE;
            if (subclassed)
                DragAcceptFiles(window, TRUE);
        }
    }
    void detach() {
        if (!window)
            return;
        target->onFile = {};
        target->highlight = {};
        if (registered)
            RevokeDragDrop(window);
        if (subclassed && IsWindow(window)) {
            DragAcceptFiles(window, FALSE);
            RemoveWindowSubclass(window, fileMessage, 1);
        }
        target->Release();
        if (initializedOle)
            OleUninitialize();
        window = nullptr;
        target = nullptr;
        initializedOle = registered = subclassed = false;
    }
};
} // namespace onion
#endif
