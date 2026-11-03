#include "platform/PrivacyScan.h"

#include <regex>
#include <unordered_set>

namespace tahoe {

namespace {

// Частые имена (в нижнем регистре): строгий уровень скрывает имя и фамилию после него
const std::unordered_set<std::wstring>& firstNames() {
    static const std::unordered_set<std::wstring> names = {
        // русские мужские и уменьшительные
        L"александр", L"алексей", L"андрей", L"антон", L"артём", L"артем", L"борис", L"вадим", L"валерий", L"василий", L"виктор",
        L"виталий", L"владимир", L"владислав", L"вячеслав", L"геннадий", L"георгий", L"глеб", L"григорий", L"даниил", L"денис",
        L"дмитрий", L"евгений", L"егор", L"иван", L"игорь", L"илья", L"кирилл", L"константин", L"леонид", L"максим", L"матвей",
        L"михаил", L"никита", L"николай", L"олег", L"павел", L"пётр", L"петр", L"роман", L"руслан", L"сергей", L"станислав",
        L"степан", L"тимофей", L"тимур", L"фёдор", L"федор", L"юрий", L"ярослав", L"саша", L"лёша", L"леша", L"дима", L"женя",
        L"ваня", L"миша", L"коля", L"паша", L"серёжа", L"сережа", L"костя", L"витя", L"вова", L"слава", L"толя", L"гриша",
        // русские женские
        L"александра", L"алина", L"алиса", L"анастасия", L"ангелина", L"анна", L"валентина", L"валерия", L"варвара", L"вера",
        L"вероника", L"виктория", L"галина", L"дарья", L"диана", L"ева", L"евгения", L"екатерина", L"елена", L"елизавета",
        L"зоя", L"инна", L"ирина", L"карина", L"кира", L"кристина", L"ксения", L"лариса", L"любовь", L"людмила", L"маргарита",
        L"марина", L"мария", L"милана", L"надежда", L"наталья", L"наталия", L"нина", L"оксана", L"ольга", L"полина",
        L"светлана", L"софия", L"софья", L"тамара", L"татьяна", L"ульяна", L"юлия", L"яна", L"аня", L"настя", L"катя", L"лена",
        L"маша", L"наташа", L"оля", L"света", L"таня", L"юля", L"даша", L"ира", L"ксюша", L"люба", L"надя", L"соня",
        // английские
        L"james", L"john", L"robert", L"michael", L"william", L"david", L"richard", L"joseph", L"thomas", L"charles",
        L"christopher", L"daniel", L"matthew", L"anthony", L"mark", L"steven", L"paul", L"andrew", L"joshua", L"kevin",
        L"brian", L"george", L"edward", L"ryan", L"jacob", L"nicholas", L"eric", L"jonathan", L"justin", L"peter", L"alex",
        L"alexander", L"oliver", L"noah", L"liam", L"lucas", L"ethan", L"mike", L"nick", L"tom", L"sam", L"ben", L"jack",
        L"harry", L"mary", L"patricia", L"jennifer", L"linda", L"elizabeth", L"barbara", L"susan", L"jessica", L"sarah",
        L"karen", L"nancy", L"lisa", L"betty", L"sandra", L"ashley", L"emily", L"emma", L"olivia", L"sophia", L"anna", L"kate",
        L"laura", L"maria", L"julia", L"anne", L"jane", L"amy", L"rachel", L"hannah", L"chloe", L"grace", L"lucy"};
    return names;
}

// Окончания фамилий: «Петров», «Иванова», «Достоевский», «Шевченко», «Петрович»
bool surnameLike(const std::wstring& lower) {
    static const wchar_t* ends[] = {L"ов", L"ова", L"ев", L"ева", L"ёв", L"ёва", L"ин", L"ина", L"ын", L"ына", L"ский", L"ская", L"цкий",
                                    L"цкая", L"енко", L"ович", L"евич", L"овна", L"евна", L"ук", L"юк"};
    if (lower.size() < 4) return false;
    for (const wchar_t* e : ends) {
        const size_t n = wcslen(e);
        if (lower.size() > n + 1 && lower.compare(lower.size() - n, n, e) == 0) return true;
    }
    return false;
}

// Слова-признаки адреса: само слово и следующие (название, номер дома) — скрыть
bool addressWord(const std::wstring& lower) {
    static const std::unordered_set<std::wstring> words = {
        L"ул", L"ул.", L"улица", L"проспект", L"пр-т", L"пр.", L"просп.", L"переулок", L"пер.", L"шоссе", L"бульвар", L"б-р",
        L"площадь", L"пл.", L"набережная", L"наб.", L"микрорайон", L"мкр", L"мкр.", L"квартира", L"кв.", L"дом", L"д.", L"корпус",
        L"корп.", L"street", L"st.", L"avenue", L"ave", L"ave.", L"road", L"rd.", L"boulevard", L"blvd", L"lane", L"apt", L"apt."};
    return words.count(lower) > 0;
}

// Слова, после которых идёт секрет: «код: 1234», «Пароль qwerty», «PIN 0000»
bool secretKey(const std::wstring& lower) {
    static const wchar_t* keys[] = {L"код",   L"code",   L"pin",  L"пин",    L"пароль", L"password", L"passcode", L"otp",   L"token",
                                    L"токен", L"секрет", L"secret", L"ключ", L"key",    L"логин",  L"login",    L"cvv",    L"cvc"};
    for (const wchar_t* k : keys)
        if (lower.rfind(k, 0) == 0) return true;
    return false;
}

std::wstring lowered(std::wstring s) {
    CharLowerBuffW(s.data(), (DWORD)s.size());
    // знаки препинания по краям — не часть слова
    while (!s.empty() && wcschr(L",;:!?()[]{}«»\"'", s.back())) s.pop_back();
    while (!s.empty() && wcschr(L",;:!?()[]{}«»\"'", s.front())) s.erase(s.begin());
    return s;
}

bool capitalized(const std::wstring& w) {
    for (wchar_t c : w) {
        if (iswalpha(c) || (c >= 0x0400 && c <= 0x04FF)) return IsCharUpperW(c) != 0;
        if (!wcschr(L"«\"'(", c)) return false;
    }
    return false;
}

// Длинная строка из букв и цифр вперемешку — ключ, токен, пароль
bool tokenLike(const std::wstring& w) {
    if (w.size() < 16) return false;
    int letters = 0, digits = 0;
    for (wchar_t c : w) {
        if (iswdigit(c)) ++digits;
        else if (iswalpha(c)) ++letters;
        else if (!wcschr(L"-_=+/.", c)) return false;
    }
    return letters >= 4 && digits >= 3;
}

RectF unite(const RectF& a, const RectF& b) {
    const float x0 = std::min(a.x, b.x), y0 = std::min(a.y, b.y);
    return RectF{x0, y0, std::max(a.right(), b.right()) - x0, std::max(a.bottom(), b.bottom()) - y0};
}

} // namespace

std::vector<RectF> privacyRects(const TextScan& scan, PrivacyLevel level) {
    std::vector<RectF> out;
    if (level == PrivacyLevel::Off) return out;
    // Почты; телефоны и длинные номера (карты, счета: 7–19 цифр с пробелами, дефисами, скобками); IBAN
    static const std::wregex email(LR"([A-Za-z0-9._%+\-]+@[A-Za-z0-9.\-]+\.[A-Za-z]{2,})");
    static const std::wregex number(LR"((?:\+?\d[\s\-().]{0,2}){7,19}\d)");
    static const std::wregex iban(LR"(\b[A-Z]{2}\d{2}(?:\s?[A-Z0-9]{4}){3,7}\b)");
    for (const TextLine& line : scan.lines) {
        const size_t n = line.words.size();
        std::vector<bool> hide(n, level == PrivacyLevel::All);
        if (level != PrivacyLevel::All) {
            // Строка из слов и где в ней какое слово — находку по символам переводим в слова
            std::wstring text;
            std::vector<std::pair<size_t, size_t>> span;
            for (const TextWord& w : line.words) {
                if (!text.empty()) text += L' ';
                span.push_back({text.size(), text.size() + w.text.size()});
                text += w.text;
            }
            auto mark = [&](const std::wregex& re) {
                for (auto it = std::wsregex_iterator(text.begin(), text.end(), re); it != std::wsregex_iterator(); ++it) {
                    const size_t a = (size_t)it->position(), b = a + (size_t)it->length();
                    for (size_t i = 0; i < n; ++i)
                        if (span[i].first < b && span[i].second > a) hide[i] = true;
                }
            };
            mark(email);
            mark(number);
            mark(iban);
            if (level == PrivacyLevel::Strict) {
                for (size_t i = 0; i < n; ++i) {
                    const std::wstring& raw = line.words[i].text;
                    const std::wstring w = lowered(raw);
                    if (w.empty()) continue;
                    if (tokenLike(w)) hide[i] = true;
                    if (secretKey(w)) {
                        // «Код: 1234» — значение после слова (или в нём же после двоеточия)
                        if (const size_t colon = raw.find(L':'); colon != std::wstring::npos && colon + 1 < raw.size()) hide[i] = true;
                        if (i + 1 < n) hide[i + 1] = true;
                    }
                    if (capitalized(raw) && firstNames().count(w)) {
                        hide[i] = true;
                        if (i + 1 < n && capitalized(line.words[i + 1].text)) hide[i + 1] = true; // фамилия
                        if (i > 0 && capitalized(line.words[i - 1].text) && surnameLike(lowered(line.words[i - 1].text))) hide[i - 1] = true;
                    } else if (capitalized(raw) && surnameLike(w) && i + 1 < n && capitalized(line.words[i + 1].text) &&
                               firstNames().count(lowered(line.words[i + 1].text))) {
                        hide[i] = true; // «Петров Иван»
                    }
                    if (addressWord(w))
                        for (size_t k = i; k < n && k <= i + 3; ++k) hide[k] = true;
                }
            }
        }
        // Соседние скрытые слова — одной рамкой
        std::optional<RectF> run;
        for (size_t i = 0; i <= n; ++i) {
            if (i < n && hide[i]) {
                run = run ? unite(*run, line.words[i].box) : line.words[i].box;
                continue;
            }
            if (run) {
                const float pad = std::max(2.0f, run->h * 0.15f);
                out.push_back(RectF{run->x - pad, run->y - pad, run->w + 2 * pad, run->h + 2 * pad});
                run.reset();
            }
        }
    }
    // QR-коды на строгом уровне — тоже личное (ссылки входа, ключи)
    if (level != PrivacyLevel::Basic)
        for (const QrCode& c : scan.codes)
        out.push_back(RectF{(float)c.box.left, (float)c.box.top, (float)(c.box.right - c.box.left), (float)(c.box.bottom - c.box.top)});
    return out;
}

} // namespace tahoe
