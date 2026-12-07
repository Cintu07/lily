// ui_e.inc: ui automation. the window is drawn by hand, so a screen reader sees nothing unless the window
// describes itself. every hit area that has a name becomes an element with a role, a state and the
// patterns that fit it, and the page title becomes a text element. all of it is built from a snapshot
// that is only refreshed while an automation client is listening, so it costs nothing otherwise.

static std::vector<A11yNode> g_a11y;
static CRITICAL_SECTION g_a11yCs;
static bool g_a11yCsReady = false;
static const UINT WM_A11Y_ACT = WM_APP + 40, WM_A11Y_FOCUS = WM_APP + 41;

static void A11yInit() {
    if (!g_a11yCsReady) { InitializeCriticalSection(&g_a11yCs); g_a11yCsReady = true; }
}
// called at the end of a frame. the snapshot is the hits in draw order, in front of the page title
static void PublishA11y() {
    if (!UiaClientsAreListening()) return;
    A11yInit();
    std::vector<A11yNode> v;
    if (!g_pageTitleA11y.name.empty()) v.push_back(g_pageTitleA11y);
    for (auto& h : g_hits) {
        if (h.name.empty() || h.kind == HK_SCRIM) continue;
        A11yNode n;
        n.key = h.key; n.name = h.name; n.help = h.help; n.role = h.role; n.state = h.state; n.r = h.r;
        v.push_back(std::move(n));
    }
    EnterCriticalSection(&g_a11yCs);
    g_a11y.swap(v);
    LeaveCriticalSection(&g_a11yCs);
}
static bool A11ySnap(int key, A11yNode& out, int* index = nullptr) {
    A11yInit();
    bool ok = false;
    EnterCriticalSection(&g_a11yCs);
    for (size_t i = 0; i < g_a11y.size(); i++)
        if (g_a11y[i].key == key) { out = g_a11y[i]; if (index) *index = (int)i; ok = true; break; }
    LeaveCriticalSection(&g_a11yCs);
    return ok;
}
static bool A11yAt(int index, A11yNode& out) {
    A11yInit();
    bool ok = false;
    EnterCriticalSection(&g_a11yCs);
    if (index >= 0 && index < (int)g_a11y.size()) { out = g_a11y[(size_t)index]; ok = true; }
    LeaveCriticalSection(&g_a11yCs);
    return ok;
}
static int A11yCount() {
    A11yInit();
    EnterCriticalSection(&g_a11yCs);
    int n = (int)g_a11y.size();
    LeaveCriticalSection(&g_a11yCs);
    return n;
}

class A11yRoot;
static A11yRoot* A11yRootProvider();
static IRawElementProviderSimple* A11yNodeProvider(int key);

class A11yRoot : public IRawElementProviderSimple, public IRawElementProviderFragment, public IRawElementProviderFragmentRoot {
    LONG ref_ = 1;
public:
    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IRawElementProviderSimple)) *ppv = static_cast<IRawElementProviderSimple*>(this);
        else if (riid == __uuidof(IRawElementProviderFragment)) *ppv = static_cast<IRawElementProviderFragment*>(this);
        else if (riid == __uuidof(IRawElementProviderFragmentRoot)) *ppv = static_cast<IRawElementProviderFragmentRoot*>(this);
        else return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return (ULONG)InterlockedIncrement(&ref_); }
    IFACEMETHODIMP_(ULONG) Release() override { LONG r = InterlockedDecrement(&ref_); if (r == 0) delete this; return (ULONG)r; }
    // simple
    IFACEMETHODIMP get_ProviderOptions(ProviderOptions* o) override { *o = ProviderOptions_ServerSideProvider; return S_OK; }
    IFACEMETHODIMP GetPatternProvider(PATTERNID, IUnknown** p) override { *p = nullptr; return S_OK; }
    IFACEMETHODIMP GetPropertyValue(PROPERTYID id, VARIANT* v) override {
        VariantInit(v);
        if (id == UIA_NamePropertyId) { v->vt = VT_BSTR; v->bstrVal = SysAllocString(L"lily"); }
        return S_OK;
    }
    IFACEMETHODIMP get_HostRawElementProvider(IRawElementProviderSimple** p) override {
        return g_mainWnd ? UiaHostProviderFromHwnd(g_mainWnd, p) : (*p = nullptr, S_OK);
    }
    // fragment
    IFACEMETHODIMP Navigate(NavigateDirection dir, IRawElementProviderFragment** out) override {
        *out = nullptr;
        if (dir == NavigateDirection_FirstChild || dir == NavigateDirection_LastChild) {
            int n = A11yCount();
            if (n > 0) {
                A11yNode node;
                if (A11yAt(dir == NavigateDirection_FirstChild ? 0 : n - 1, node)) {
                    IRawElementProviderSimple* s = A11yNodeProvider(node.key);
                    if (s) { s->QueryInterface(__uuidof(IRawElementProviderFragment), (void**)out); s->Release(); }
                }
            }
        }
        return S_OK;
    }
    IFACEMETHODIMP GetRuntimeId(SAFEARRAY** a) override { *a = nullptr; return S_OK; }
    IFACEMETHODIMP get_BoundingRectangle(UiaRect* r) override {
        RECT c{};
        POINT o{0, 0};
        if (g_mainWnd) { GetClientRect(g_mainWnd, &c); ClientToScreen(g_mainWnd, &o); }
        r->left = o.x; r->top = o.y; r->width = c.right; r->height = c.bottom;
        return S_OK;
    }
    IFACEMETHODIMP GetEmbeddedFragmentRoots(SAFEARRAY** a) override { *a = nullptr; return S_OK; }
    IFACEMETHODIMP SetFocus() override { return S_OK; }
    IFACEMETHODIMP get_FragmentRoot(IRawElementProviderFragmentRoot** r) override { *r = this; AddRef(); return S_OK; }
    // root
    IFACEMETHODIMP ElementProviderFromPoint(double x, double y, IRawElementProviderFragment** out) override {
        *out = nullptr;
        POINT p{(LONG)x, (LONG)y};
        if (g_mainWnd) ScreenToClient(g_mainWnd, &p);
        int n = A11yCount();
        for (int i = n - 1; i >= 0; i--) {
            A11yNode node;
            if (A11yAt(i, node) && !node.text && p.x >= node.r.left && p.x < node.r.right && p.y >= node.r.top && p.y < node.r.bottom) {
                IRawElementProviderSimple* s = A11yNodeProvider(node.key);
                if (s) { s->QueryInterface(__uuidof(IRawElementProviderFragment), (void**)out); s->Release(); }
                return S_OK;
            }
        }
        return S_OK;
    }
    IFACEMETHODIMP GetFocus(IRawElementProviderFragment** out) override {
        *out = nullptr;
        A11yNode node;
        if (g_focusKey >= 0 && A11ySnap(g_focusKey, node)) {
            IRawElementProviderSimple* s = A11yNodeProvider(node.key);
            if (s) { s->QueryInterface(__uuidof(IRawElementProviderFragment), (void**)out); s->Release(); }
        }
        return S_OK;
    }
};
static A11yRoot* g_a11yRoot = nullptr;
static A11yRoot* A11yRootProvider() {
    if (!g_a11yRoot) g_a11yRoot = new A11yRoot();
    return g_a11yRoot;
}

class A11yNodeProv : public IRawElementProviderSimple, public IRawElementProviderFragment, public IInvokeProvider, public IToggleProvider,
                     public ISelectionItemProvider {
    LONG ref_ = 1;
    int key_;
public:
    explicit A11yNodeProv(int key) : key_(key) {}
    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IRawElementProviderSimple)) *ppv = static_cast<IRawElementProviderSimple*>(this);
        else if (riid == __uuidof(IRawElementProviderFragment)) *ppv = static_cast<IRawElementProviderFragment*>(this);
        else if (riid == __uuidof(IInvokeProvider)) *ppv = static_cast<IInvokeProvider*>(this);
        else if (riid == __uuidof(IToggleProvider)) *ppv = static_cast<IToggleProvider*>(this);
        else if (riid == __uuidof(ISelectionItemProvider)) *ppv = static_cast<ISelectionItemProvider*>(this);
        else return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return (ULONG)InterlockedIncrement(&ref_); }
    IFACEMETHODIMP_(ULONG) Release() override { LONG r = InterlockedDecrement(&ref_); if (r == 0) delete this; return (ULONG)r; }
    // simple
    IFACEMETHODIMP get_ProviderOptions(ProviderOptions* o) override { *o = ProviderOptions_ServerSideProvider; return S_OK; }
    IFACEMETHODIMP GetPatternProvider(PATTERNID id, IUnknown** p) override {
        *p = nullptr;
        A11yNode n;
        if (!A11ySnap(key_, n)) return UIA_E_ELEMENTNOTAVAILABLE;
        if (id == UIA_InvokePatternId && !n.text &&
            (n.role == UIA_ButtonControlTypeId || n.role == UIA_ListItemControlTypeId || n.role == UIA_HyperlinkControlTypeId || n.role == UIA_EditControlTypeId))
            *p = static_cast<IInvokeProvider*>(this);
        else if (id == UIA_TogglePatternId && n.role == UIA_CheckBoxControlTypeId)
            *p = static_cast<IToggleProvider*>(this);
        else if (id == UIA_SelectionItemPatternId && (n.role == UIA_TabItemControlTypeId || n.role == UIA_ListItemControlTypeId))
            *p = static_cast<ISelectionItemProvider*>(this);
        if (*p) AddRef();
        return S_OK;
    }
    IFACEMETHODIMP GetPropertyValue(PROPERTYID id, VARIANT* v) override {
        VariantInit(v);
        A11yNode n;
        if (!A11ySnap(key_, n)) return UIA_E_ELEMENTNOTAVAILABLE;
        auto b = [&](bool x) { v->vt = VT_BOOL; v->boolVal = x ? VARIANT_TRUE : VARIANT_FALSE; };
        switch (id) {
        case UIA_NamePropertyId: v->vt = VT_BSTR; v->bstrVal = SysAllocString(n.name.c_str()); break;
        case UIA_HelpTextPropertyId: if (!n.help.empty()) { v->vt = VT_BSTR; v->bstrVal = SysAllocString(n.help.c_str()); } break;
        case UIA_ControlTypePropertyId: v->vt = VT_I4; v->lVal = n.role; break;
        case UIA_IsEnabledPropertyId: b(true); break;
        case UIA_IsControlElementPropertyId: b(true); break;
        case UIA_IsContentElementPropertyId: b(true); break;
        case UIA_IsKeyboardFocusablePropertyId: b(!n.text); break;
        case UIA_HasKeyboardFocusPropertyId: b(n.key == g_focusKey && !n.text); break;
        case UIA_FrameworkIdPropertyId: v->vt = VT_BSTR; v->bstrVal = SysAllocString(L"lily"); break;
        case UIA_AutomationIdPropertyId: { wchar_t buf[32]; _snwprintf_s(buf, 32, _TRUNCATE, L"lily-%d", n.key); v->vt = VT_BSTR; v->bstrVal = SysAllocString(buf); break; }
        default: break;
        }
        return S_OK;
    }
    IFACEMETHODIMP get_HostRawElementProvider(IRawElementProviderSimple** p) override { *p = nullptr; return S_OK; }
    // fragment
    IFACEMETHODIMP Navigate(NavigateDirection dir, IRawElementProviderFragment** out) override {
        *out = nullptr;
        if (dir == NavigateDirection_Parent) { *out = A11yRootProvider(); (*out)->AddRef(); return S_OK; }
        int idx = -1;
        A11yNode n;
        if (!A11ySnap(key_, n, &idx)) return UIA_E_ELEMENTNOTAVAILABLE;
        int want = dir == NavigateDirection_NextSibling ? idx + 1 : dir == NavigateDirection_PreviousSibling ? idx - 1 : -1;
        A11yNode sib;
        if (want >= 0 && A11yAt(want, sib)) {
            IRawElementProviderSimple* s = A11yNodeProvider(sib.key);
            if (s) { s->QueryInterface(__uuidof(IRawElementProviderFragment), (void**)out); s->Release(); }
        }
        return S_OK;
    }
    IFACEMETHODIMP GetRuntimeId(SAFEARRAY** a) override {
        SAFEARRAY* sa = SafeArrayCreateVector(VT_I4, 0, 2);
        if (!sa) return E_OUTOFMEMORY;
        LONG i = 0, v = UiaAppendRuntimeId;
        SafeArrayPutElement(sa, &i, &v);
        i = 1; v = key_;
        SafeArrayPutElement(sa, &i, &v);
        *a = sa;
        return S_OK;
    }
    IFACEMETHODIMP get_BoundingRectangle(UiaRect* r) override {
        A11yNode n;
        if (!A11ySnap(key_, n)) return UIA_E_ELEMENTNOTAVAILABLE;
        POINT o{n.r.left, n.r.top};
        if (g_mainWnd) ClientToScreen(g_mainWnd, &o);
        r->left = o.x; r->top = o.y; r->width = n.r.right - n.r.left; r->height = n.r.bottom - n.r.top;
        return S_OK;
    }
    IFACEMETHODIMP GetEmbeddedFragmentRoots(SAFEARRAY** a) override { *a = nullptr; return S_OK; }
    IFACEMETHODIMP SetFocus() override { if (g_mainWnd) PostMessageW(g_mainWnd, WM_A11Y_FOCUS, (WPARAM)key_, 0); return S_OK; }
    IFACEMETHODIMP get_FragmentRoot(IRawElementProviderFragmentRoot** r) override { *r = A11yRootProvider(); (*r)->AddRef(); return S_OK; }
    // patterns. every action runs on the window's own thread
    IFACEMETHODIMP Invoke() override { if (g_mainWnd) PostMessageW(g_mainWnd, WM_A11Y_ACT, (WPARAM)key_, 0); return S_OK; }
    IFACEMETHODIMP Toggle() override { if (g_mainWnd) PostMessageW(g_mainWnd, WM_A11Y_ACT, (WPARAM)key_, 0); return S_OK; }
    IFACEMETHODIMP get_ToggleState(ToggleState* s) override {
        A11yNode n;
        if (!A11ySnap(key_, n)) return UIA_E_ELEMENTNOTAVAILABLE;
        *s = n.state == 1 ? ToggleState_On : ToggleState_Off;
        return S_OK;
    }
    IFACEMETHODIMP Select() override { if (g_mainWnd) PostMessageW(g_mainWnd, WM_A11Y_ACT, (WPARAM)key_, 0); return S_OK; }
    IFACEMETHODIMP AddToSelection() override { return UIA_E_INVALIDOPERATION; }
    IFACEMETHODIMP RemoveFromSelection() override { return UIA_E_INVALIDOPERATION; }
    IFACEMETHODIMP get_IsSelected(BOOL* b) override {
        A11yNode n;
        if (!A11ySnap(key_, n)) return UIA_E_ELEMENTNOTAVAILABLE;
        *b = n.state == 1;
        return S_OK;
    }
    IFACEMETHODIMP get_SelectionContainer(IRawElementProviderSimple** p) override { *p = nullptr; return S_OK; }
};
static IRawElementProviderSimple* A11yNodeProvider(int key) {
    return static_cast<IRawElementProviderSimple*>(new A11yNodeProv(key));
}
static void A11yFocusChanged() {
    if (!UiaClientsAreListening() || g_focusKey < 0) return;
    IRawElementProviderSimple* p = A11yNodeProvider(g_focusKey);
    if (p) { UiaRaiseAutomationEvent(p, UIA_AutomationFocusChangedEventId); p->Release(); }
}
static void A11yStructureChanged() {
    if (!UiaClientsAreListening()) return;
    UiaRaiseStructureChangedEvent(static_cast<IRawElementProviderSimple*>(A11yRootProvider()), StructureChangeType_ChildrenInvalidated, nullptr, 0);
}
