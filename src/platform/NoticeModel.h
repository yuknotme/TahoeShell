#pragma once
#include "common.h"
#include <array>
#include <utility>

namespace tahoe {

// После декодирования байты неизменяемы. Очередь, история, баннер и его исчезающий слой
// разделяют одну копию. Покадровое копирование баннера больше не копирует фотографию.
class NoticePixels {
public:
    using Bytes = std::vector<uint8_t>;
    NoticePixels& operator=(Bytes data) {
        data_ = std::make_shared<const Bytes>(std::move(data));
        return *this;
    }
    bool empty() const { return !data_ || data_->empty(); }
    size_t size() const { return data_ ? data_->size() : 0; }
    const Bytes& get() const {
        static const Bytes blank;
        return data_ ? *data_ : blank;
    }
    void reset() { data_.reset(); }
private:
    std::shared_ptr<const Bytes> data_;
};

// Уведомление Windows (то, что показано в Центре уведомлений)
struct Notice {
    uint32_t id = 0;
    std::wstring aumid, app;          // программа: AppUserModelID и имя
    std::wstring title, body;         // первая строка (отправитель, заголовок) и остальные
    int64_t time = 0;                 // когда пришло: мс от 1970 (UTC)
    NoticePixels logo;        // значок программы от Windows (PBGRA, logoSide²), если она его отдаёт
    UINT logoSide = 0;
    float accent[3] = {1, 1, 1};      // цвет программы — самый живой цвет значка
    NoticePixels photo;       // фото отправителя из тоста (PBGRA, photoSide², квадрат из середины), если программа его кладёт
    UINT photoSide = 0;
    bool photoRound = false;          // программа просила круг (hint-crop="circle"); иначе — скруглённый квадрат
    NoticePixels picture;     // картинка сообщения из тоста (PBGRA, pictureW × pictureH, не больше pictureMax по стороне)
    UINT pictureW = 0, pictureH = 0;
    std::wstring inputId, replyAction; // фиксируем адрес до начала ввода
    size_t bytes() const { return logo.size() + photo.size() + picture.size(); }
    bool same(const Notice& other) const { return id == other.id && time == other.time && aumid == other.aumid; }
    bool canReply = false;            // в тосте поле ответа и кнопка к нему, у программы свой активатор COM (Telegram Desktop)
    std::wstring replyHint;           // подсказка поля ответа из тоста (placeHolderContent)
};

inline constexpr size_t kNoticeCount = 20;
inline constexpr size_t kNoticeBytes = 12u << 20;
inline constexpr UINT kNoticeMaxSide = 512;
inline bool reasonableImage(UINT w, UINT h) {
    return w && h && std::max(w,h) <= 16384u && (uint64_t)w * h <= 48'000'000;
}

struct NoticeStamp {
    uint32_t id;
    int64_t time;
    bool operator==(const NoticeStamp&) const = default;
    bool operator<(const NoticeStamp& b) const { return time != b.time ? time < b.time : id < b.id; }
    bool matches(const Notice& n) const { return id == n.id && time == n.time; }
};

// Сначала выбираем свежие записи по метаданным. Временный список тоже ограничен.
// Уведомления Windows могут идти в произвольном порядке. Значок и XML старых не нужны.
template<class Value>
class NewestNotices {
public:
    using Item = std::pair<NoticeStamp,Value>;
    void offer(NoticeStamp stamp, const Value& value) {
        if (items.size() >= kNoticeCount && !(items.back().first < stamp)) return;
        auto sameId = std::find_if(items.begin(),items.end(),[&](const auto& p){ return p.first.id == stamp.id; });
        if (sameId != items.end()) {
            if (!(sameId->first < stamp)) return;
            items.erase(sameId);
        }
        if (items.size() == kNoticeCount) items.pop_back();
        items.emplace(std::lower_bound(items.begin(),items.end(),stamp,[](const auto& p, NoticeStamp s){ return s < p.first; }),stamp,value);
    }
    std::vector<Item> items;
};

struct NoticeBatch {
    std::vector<Notice> history;  // от нового к старому
    std::vector<NoticeStamp> arrived;
    bool reset = false;
    bool isNew(const Notice& n) const {
        return std::any_of(arrived.begin(),arrived.end(),[&](const auto& s){ return s.matches(n); });
    }
};

// Под одним замком. Даже если UI занят, хранится один целостный срез и только живые
// новые ID. Событие от старого запуска — просто просьба проверить актуальный срез.
class NoticeInbox {
public:
    bool publish(std::vector<Notice> next, bool baseline, bool force = false) {
        if (next.size() > kNoticeCount) next.resize(kNoticeCount);
        size_t budget = kNoticeBytes;
        for (Notice& n : next) {
            if (n.bytes() > budget) { n.picture.reset(); n.pictureW = n.pictureH = 0; }
            if (n.bytes() > budget) { n.photo.reset(); n.photoSide = 0; }
            if (n.bytes() > budget) { n.logo.reset(); n.logoSide = 0; }
            budget -= n.bytes();
        }
        if (!baseline && !force && std::equal(next.begin(),next.end(),state_.history.begin(),state_.history.end(),
                                             [](const auto& a,const auto& b){return a.same(b);})) return dirty_ && !posted_;
        if (baseline) {
            state_.reset = true;
            state_.arrived.clear();
        } else {
            std::erase_if(state_.arrived,[&](const auto& s){
                return std::none_of(next.begin(),next.end(),[&](const auto& n){return s.matches(n);});
            });
            for (const Notice& n : next) {
                NoticeStamp stamp{n.id,n.time};
                if (std::any_of(state_.history.begin(),state_.history.end(),[&](const auto& old){return old.same(n);})) continue;
                // После удаления свежего сообщения в нижнюю строку поднимается старое.
                if (state_.history.size() == kNoticeCount) {
                    const auto& tail = state_.history.back();
                    if (stamp < NoticeStamp{tail.id,tail.time}) continue;
                }
                if (!state_.isNew(n)) state_.arrived.push_back(stamp);
            }
        }
        state_.history = std::move(next);
        dirty_ = true;
        return !posted_;
    }
    void posted(bool ok) { posted_ = ok; }
    std::optional<NoticeBatch> take() {
        posted_ = false;
        if (!dirty_) return std::nullopt;
        dirty_ = false;
        NoticeBatch batch = state_;
        state_.arrived.clear();
        state_.reset = false;
        return batch;
    }
    void clear() { state_ = {}; posted_ = dirty_ = false; }
    const std::vector<Notice>& current() const { return state_.history; }
private:
    NoticeBatch state_;
    bool dirty_ = false, posted_ = false;
};
} // namespace tahoe
