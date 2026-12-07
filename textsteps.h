// pure text steps for the output pipeline: self corrections, spoken numbers, emails and links.
// no windows calls in here, so the self test can run them anywhere.
#pragma once
#include <string>
#include <vector>
#include <cwctype>
#include <cwchar>
#include <algorithm>

namespace ts {

struct Tok { std::wstring lead, core, trail; bool nl = false; };

static inline std::wstring Lw(std::wstring s) {
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}
static inline bool TrailCh(wchar_t c) { return c && wcschr(L".,?!;:)\"", c) != nullptr; }
static inline bool LeadCh(wchar_t c) { return c == L'(' || c == L'"'; }

static std::vector<Tok> Tokenize(const std::wstring& s) {
    std::vector<Tok> out;
    size_t i = 0, n = s.size();
    while (i < n) {
        if (s[i] == L'\n') { Tok t; t.nl = true; out.push_back(t); i++; continue; }
        if (iswspace(s[i])) { i++; continue; }
        size_t j = i;
        while (j < n && !iswspace(s[j])) j++;
        std::wstring w = s.substr(i, j - i);
        size_t a = 0, b = w.size();
        while (a < b && LeadCh(w[a])) a++;
        while (b > a && TrailCh(w[b - 1])) b--;
        Tok t;
        t.lead = w.substr(0, a);
        t.core = w.substr(a, b - a);
        t.trail = w.substr(b);
        out.push_back(t);
        i = j;
    }
    return out;
}
static std::wstring Join(const std::vector<Tok>& v) {
    std::wstring out;
    bool first = true;
    for (auto& t : v) {
        if (t.nl) { out += L'\n'; first = true; continue; }
        if (!first) out += L' ';
        out += t.lead + t.core + t.trail;
        first = false;
    }
    return out;
}
static inline bool SentenceEnd(const Tok& t) { return t.nl || t.trail.find_first_of(L".?!") != std::wstring::npos; }

// ---- repeats and self corrections ------------------------------------------------------
// "meet at three no wait four" becomes "meet at four". "scratch that" drops the clause before it.
// "the the cat" becomes "the cat". it is a heuristic: the words that follow the marker decide
// how many words before it are replaced.
static std::wstring FixCorrections(const std::wstring& in) {
    std::vector<Tok> v = Tokenize(in);
    struct Marker { std::vector<const wchar_t*> words; bool wholeClause; };
    static const Marker markers[] = {
        {{L"scratch", L"that"}, true}, {{L"no", L"wait"}, false}, {{L"wait", L"no"}, false},
        {{L"actually", L"no"}, false}, {{L"or", L"rather"}, false}, {{L"sorry", L"i", L"meant"}, false},
    };
    auto matches = [&](size_t i, const Marker& m) {
        if (i + m.words.size() > v.size()) return false;
        for (size_t k = 0; k < m.words.size(); k++) {
            if (v[i + k].nl || Lw(v[i + k].core) != m.words[k]) return false;
            if (k + 1 < m.words.size() && !v[i + k].trail.empty()) return false;
        }
        return true;
    };
    for (size_t i = 0; i < v.size();) {
        bool hit = false;
        for (auto& m : markers) {
            if (!matches(i, m)) continue;
            size_t mlen = m.words.size();
            if (m.wholeClause) {
                size_t s = i;
                while (s > 0 && !SentenceEnd(v[s - 1])) s--;
                v.erase(v.begin() + (long)s, v.begin() + (long)(i + mlen));
                i = s;
            } else {
                // the words after the marker replace the same number of words before it. the replacement
                // ends at a clause break or at a conjunction, so "three no wait four and email" only swaps one word
                static const wchar_t* stops[] = {L"and", L"but", L"or", L"then", L"so", L"because", L"also", L"please", L"thanks"};
                size_t after = i + mlen, n = 0;
                while (after + n < v.size() && n < 4) {
                    const Tok& t = v[after + n];
                    bool stop = t.nl;
                    for (auto* sw : stops) if (n > 0 && Lw(t.core) == sw) stop = true;
                    if (stop) break;
                    n++;
                    if (t.trail.find_first_of(L".?!,;:") != std::wstring::npos) break;
                }
                size_t s = i, cnt = 0;
                while (s > 0 && cnt < n && !SentenceEnd(v[s - 1])) { s--; cnt++; }
                if (n == 0) s = i;
                v.erase(v.begin() + (long)i, v.begin() + (long)(i + mlen));
                v.erase(v.begin() + (long)s, v.begin() + (long)i);
                i = s;
            }
            hit = true;
            break;
        }
        if (!hit) i++;
    }
    static const wchar_t* keep[] = {L"no", L"very", L"really", L"so", L"bye", L"yes", L"ha", L"that", L"had"};
    for (size_t i = 1; i < v.size();) {
        Tok &a = v[i - 1], &b = v[i];
        bool same = !a.nl && !b.nl && a.trail.empty() && b.core.size() >= 2 && Lw(a.core) == Lw(b.core);
        if (same) {
            for (wchar_t c : b.core) if (!iswalpha(c)) same = false;
            for (auto* k : keep) if (Lw(b.core) == k) same = false;
        }
        if (same) { a.trail = b.trail; v.erase(v.begin() + (long)i); }
        else i++;
    }
    return Join(v);
}

// ---- spoken numbers ----------------------------------------------------------------------
static int UnitVal(const std::wstring& w) {
    static const wchar_t* u[] = {L"zero", L"one", L"two", L"three", L"four", L"five", L"six", L"seven", L"eight", L"nine", L"ten",
                                 L"eleven", L"twelve", L"thirteen", L"fourteen", L"fifteen", L"sixteen", L"seventeen",
                                 L"eighteen", L"nineteen"};
    for (int i = 0; i < 20; i++) if (w == u[i]) return i;
    return -1;
}
static int TensVal(const std::wstring& w) {
    static const wchar_t* t[] = {L"twenty", L"thirty", L"forty", L"fifty", L"sixty", L"seventy", L"eighty", L"ninety"};
    for (int i = 0; i < 8; i++) if (w == t[i]) return (i + 2) * 10;
    return -1;
}
// parses one number starting at token i. returns the number of tokens used, 0 if there is none.
static size_t ParseNumber(const std::vector<Tok>& v, size_t i, long long& value, std::wstring& frac, bool& percent, bool& endsHard) {
    long long total = 0, cur = 0;
    int last = 0; // 1 units, 2 tens, 3 hundred, 4 thousand or million, 5 "and", 6 teens
    size_t j = i;
    bool any = false;
    while (j < v.size() && !v[j].nl) {
        if (j > i && !v[j - 1].trail.empty()) break;
        std::wstring w = Lw(v[j].core);
        int u = UnitVal(w), t = TensVal(w);
        if (u >= 10) {
            if (last == 0 || last == 3 || last == 4 || last == 5) { cur += u; last = 6; }
            else break;
        } else if (u >= 0) {
            if (last == 0 || last == 3 || last == 4 || last == 5 || last == 2) { if (u == 0 && last != 0) break; cur += u; last = 1; }
            else break;
        } else if (t > 0) {
            if (last == 0 || last == 3 || last == 4 || last == 5) { cur += t; last = 2; }
            else break;
        } else if (w == L"hundred") {
            if ((last == 1 || last == 2 || last == 6) && cur > 0 && cur < 100) { cur *= 100; last = 3; }
            else break;
        } else if (w == L"thousand" || w == L"million") {
            if (cur > 0 && last != 5) { total += cur * (w == L"thousand" ? 1000LL : 1000000LL); cur = 0; last = 4; }
            else break;
        } else if (w == L"and") {
            bool nextIsNum = j + 1 < v.size() && !v[j + 1].nl && (UnitVal(Lw(v[j + 1].core)) >= 0 || TensVal(Lw(v[j + 1].core)) > 0);
            if ((last == 3 || last == 4) && nextIsNum && v[j].trail.empty()) { last = 5; }
            else break;
        } else break;
        any = true;
        j++;
    }
    if (!any) return 0;
    if (last == 5) j--; // a dangling "and" is not part of the number
    value = total + cur;
    // decimals: "three point one four"
    frac.clear();
    if (j + 1 < v.size() && !v[j].nl && v[j].trail.empty() && Lw(v[j].core) == L"point") {
        size_t k = j + 1;
        std::wstring digits;
        while (k < v.size() && !v[k].nl) {
            int d = UnitVal(Lw(v[k].core));
            if (d < 0 || d > 9) break;
            digits += (wchar_t)(L'0' + d);
            bool stop = !v[k].trail.empty();
            k++;
            if (stop) break;
        }
        if (!digits.empty()) { frac = digits; j = k; }
    }
    percent = false;
    endsHard = !v[j - 1].trail.empty();
    if (!endsHard && j < v.size() && !v[j].nl && Lw(v[j].core) == L"percent") { percent = true; j++; }
    return j - i;
}
static std::wstring SpokenNumbers(const std::wstring& in) {
    std::vector<Tok> v = Tokenize(in), out;
    for (size_t i = 0; i < v.size();) {
        if (v[i].nl) { out.push_back(v[i]); i++; continue; }
        long long val = 0;
        std::wstring frac;
        bool pct = false, hard = false;
        size_t used = ParseNumber(v, i, val, frac, pct, hard);
        if (used == 0) { out.push_back(v[i]); i++; continue; }
        std::wstring first = Lw(v[i].core);
        // years such as "twenty twenty six" or "nineteen eighty four"
        if (used == 1 && frac.empty() && !pct && (first == L"nineteen" || first == L"twenty") && i + 1 < v.size()) {
            long long v2 = 0;
            std::wstring f2;
            bool p2 = false, h2 = false;
            size_t u2 = ParseNumber(v, i + 1, v2, f2, p2, h2);
            std::wstring w2 = Lw(v[i + 1].core);
            bool tensOrTeen = TensVal(w2) > 0 || (UnitVal(w2) >= 10);
            if (u2 > 0 && tensOrTeen && f2.empty() && !p2 && v2 >= 10 && v2 <= 99 && v[i].trail.empty()) {
                Tok t;
                t.lead = v[i].lead;
                t.core = std::to_wstring((first == L"nineteen" ? 1900 : 2000) + v2);
                t.trail = v[i + u2].trail;
                out.push_back(t);
                i += 1 + u2;
                continue;
            }
        }
        // a lone small number reads better as a word: "one of the", "five minutes"
        if (used == 1 && frac.empty() && !pct && val < 10) { out.push_back(v[i]); i++; continue; }
        Tok t;
        t.lead = v[i].lead;
        t.core = std::to_wstring(val);
        if (!frac.empty()) t.core += L"." + frac;
        if (pct) t.core += L"%";
        t.trail = v[i + used - 1].trail;
        out.push_back(t);
        i += used;
    }
    return Join(out);
}

// ---- emails and links --------------------------------------------------------------------
static bool IsTld(const std::wstring& w) {
    static const wchar_t* t[] = {L"com", L"org", L"net", L"io", L"dev", L"co", L"edu", L"gov", L"app", L"ai", L"me", L"uk", L"in",
                                 L"us", L"de", L"xyz", L"tv", L"info", L"biz"};
    for (auto* x : t) if (w == x) return true;
    return false;
}
static bool IsWordChars(const std::wstring& w, const wchar_t* extra) {
    if (w.empty()) return false;
    for (wchar_t c : w) if (!iswalnum(c) && !(extra && wcschr(extra, c))) return false;
    return true;
}
static std::wstring SpokenEmailsLinks(const std::wstring& in) {
    std::vector<Tok> v = Tokenize(in);
    // emails: "john dot smith at gmail dot com"
    for (size_t i = 1; i + 3 < v.size(); i++) {
        if (v[i].nl || Lw(v[i].core) != L"at" || !v[i].trail.empty() || !v[i - 1].trail.empty()) continue;
        if (v[i - 1].nl || v[i + 1].nl || v[i + 2].nl || v[i + 3].nl) continue;
        if (!IsWordChars(v[i + 1].core, L"-") || !v[i + 1].trail.empty()) continue;
        if (Lw(v[i + 2].core) != L"dot" || !v[i + 2].trail.empty() || !IsTld(Lw(v[i + 3].core))) continue;
        if (!IsWordChars(v[i - 1].core, L"_.-")) continue;
        std::wstring dom = Lw(v[i + 1].core) + L"." + Lw(v[i + 3].core);
        size_t end = i + 3;
        while (end + 2 < v.size() && v[end].trail.empty() && !v[end + 1].nl && !v[end + 2].nl && Lw(v[end + 1].core) == L"dot" &&
               v[end + 1].trail.empty() && IsTld(Lw(v[end + 2].core))) {
            dom += L"." + Lw(v[end + 2].core);
            end += 2;
        }
        size_t s = i - 1;
        std::wstring local = Lw(v[s].core);
        while (s >= 2 && v[s - 1].trail.empty() && !v[s - 2].nl && v[s - 2].trail.empty() && IsWordChars(v[s - 2].core, L"_.-")) {
            std::wstring sym = Lw(v[s - 1].core);
            wchar_t ch = sym == L"dot" ? L'.' : sym == L"underscore" ? L'_' : sym == L"dash" ? L'-' : 0;
            if (!ch) break;
            local = Lw(v[s - 2].core) + ch + local;
            s -= 2;
        }
        Tok t;
        t.lead = v[s].lead;
        t.core = local + L"@" + dom;
        t.trail = v[end].trail;
        v.erase(v.begin() + (long)s, v.begin() + (long)end + 1);
        v.insert(v.begin() + (long)s, t);
        i = s;
    }
    // links: "github dot com slash lily", "https colon slash slash example dot org"
    std::vector<Tok> out;
    for (size_t i = 0; i < v.size();) {
        std::wstring prefix;
        size_t j = i;
        if (!v[j].nl && j + 4 < v.size() && (Lw(v[j].core) == L"https" || Lw(v[j].core) == L"http") && Lw(v[j + 1].core) == L"colon" &&
            Lw(v[j + 2].core) == L"slash" && Lw(v[j + 3].core) == L"slash") {
            prefix = Lw(v[j].core) + L"://";
            j += 4;
        }
        if (j + 2 < v.size() && !v[j].nl && Lw(v[j].core) == L"www" && v[j].trail.empty() && Lw(v[j + 1].core) == L"dot") {
            prefix += L"www.";
            j += 2;
        }
        bool ok = j + 2 < v.size() && !v[j].nl && !v[j + 1].nl && !v[j + 2].nl && IsWordChars(v[j].core, L"-") && v[j].trail.empty() &&
                  Lw(v[j + 1].core) == L"dot" && v[j + 1].trail.empty() && IsTld(Lw(v[j + 2].core));
        if (!ok) { out.push_back(v[i]); i++; continue; }
        std::wstring link = prefix + Lw(v[j].core) + L"." + Lw(v[j + 2].core);
        size_t end = j + 2;
        while (end + 2 < v.size() && v[end].trail.empty() && !v[end + 1].nl && !v[end + 2].nl && Lw(v[end + 1].core) == L"dot" &&
               v[end + 1].trail.empty() && IsTld(Lw(v[end + 2].core))) {
            link += L"." + Lw(v[end + 2].core);
            end += 2;
        }
        while (end + 2 < v.size() && v[end].trail.empty() && !v[end + 1].nl && !v[end + 2].nl && Lw(v[end + 1].core) == L"slash" &&
               v[end + 1].trail.empty() && IsWordChars(v[end + 2].core, L"-_")) {
            link += L"/" + Lw(v[end + 2].core);
            end += 2;
        }
        Tok t;
        t.lead = v[i].lead;
        t.core = link;
        t.trail = v[end].trail;
        out.push_back(t);
        i = end + 1;
    }
    return Join(out);
}

} // namespace ts
