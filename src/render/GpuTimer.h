#pragma once
#include "common.h"
#include "render/Device.h"

#include <array>

namespace tahoe {

// Время кадра на видеокарте (замер --bench, ui/AppWindow::bench): метки D3D11_QUERY_TIMESTAMP внутри
// D3D11_QUERY_TIMESTAMP_DISJOINT. Ответы читаются без ожидания (GetData с DONOTFLUSH) — кадра через 2–3, когда GPU до них
// дошёл; процессор видеокарту не ждёт. Кадр, на котором частота меток прыгала (Disjoint: смена частоты, сброс),
// выбрасывается. D2D рисует через тот же контекст устройства D3D — его работа попадает в метки.
// [M] Разность соседних меток — не работа GPU: команды уходят видеокарте пачками, и между метками она может ждать, пока
// процессор запишет и отправит следующую пачку (первый замер 03.12.2026: «стекло» 6 мс на GPU — это было ожидание, пока
// процессор 5 мс раскладывал текст строк). Поэтому каждая часть кадра — в своих метках: в конце части — метка «конец»,
// Flush (часть уходит видеокарте сразу) и метка «начало» следующей части; время части — конец минус начало, простой
// между частями не считается. Внутри долгой части D2D (процессор пишет её миллисекунды, драйвер может отправить её
// несколькими пачками) простой может попасть в счёт — это оценка сверху
class GpuFrameTimer {
public:
    static constexpr int kSlots = 28;  // номера частей (слоты замера AppWindow::kProf*)
    static constexpr int kMarks = 12;  // частей на кадр
    struct Result {
        int frame = -1;        // номер кадра замера (begin)
        double total = 0;      // мс: сумма частей (работа GPU)
        double span = 0;       // мс: от начала первой части до конца последней (с простоем)
        std::array<double, kSlots> parts{}; // мс по частям (по номеру слота)
    };

    bool init(Device& dev) {
        dev_ = &dev;
        for (Slot& s : ring_) {
            D3D11_QUERY_DESC qd{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
            if (FAILED(dev.d3d->CreateQuery(&qd, &s.disjoint))) return false;
            qd.Query = D3D11_QUERY_TIMESTAMP;
            for (auto& q : s.stamps)
                if (FAILED(dev.d3d->CreateQuery(&qd, &q))) return false;
        }
        return true;
    }

    // Начало кадра frame. Слот кольца ещё занят (GPU отстал больше чем на kRing кадров) — его ответ дожидается (счётчик waits)
    void begin(int frame) {
        if (!dev_ || open_) return;
        Slot& s = ring_[next_];
        if (s.inFlight) {
            ++waits_;
            collectSlot(s, true);
        }
        s.frame = frame;
        s.count = 0;
        s.inFlight = true;
        dev_->ctx->Begin(s.disjoint.Get());
        stamp(s, -1); // начало первой части
        open_ = &s;
    }
    // Конец части slot: метка, отправка видеокарте, начало следующей части
    void mark(int slot) {
        if (!open_ || open_->count + 2 > (int)open_->stamps.size()) return;
        stamp(*open_, slot);
        dev_->ctx->Flush();
        stamp(*open_, -1);
    }
    void end() {
        if (!open_) return;
        dev_->ctx->End(open_->disjoint.Get());
        open_ = nullptr;
        next_ = (next_ + 1) % kRing;
    }
    // Готовые ответы — в out (без ожидания; wait — дождаться всех: конец замера)
    void collect(std::vector<Result>& out, bool wait) {
        if (wait && dev_) dev_->ctx->Flush();
        for (int k = 0; k < kRing; ++k) {
            Slot& s = ring_[(next_ + k) % kRing]; // от старого к новому
            if (s.inFlight && collectSlot(s, wait)) out.push_back(s.result);
        }
    }
    int disjoint() const { return disjoint_; }
    int waits() const { return waits_; }

private:
    static constexpr int kRing = 8;
    struct Slot {
        ComPtr<ID3D11Query> disjoint;
        std::array<ComPtr<ID3D11Query>, kMarks * 2 + 1> stamps;
        std::array<int, kMarks * 2 + 1> slots{}; // −1 — начало части, иначе — конец части этого слота
        int count = 0, frame = -1;
        bool inFlight = false;
        Result result;
    };
    void stamp(Slot& s, int slot) {
        s.slots[s.count] = slot;
        dev_->ctx->End(s.stamps[s.count].Get());
        ++s.count;
    }
    // true — ответ готов и годен (в s.result)
    bool collectSlot(Slot& s, bool wait) {
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
        const UINT flags = wait ? 0 : D3D11_ASYNC_GETDATA_DONOTFLUSH;
        HRESULT hr;
        while ((hr = dev_->ctx->GetData(s.disjoint.Get(), &dj, sizeof(dj), flags)) == S_FALSE && wait) Sleep(0);
        if (hr != S_OK) {
            if (FAILED(hr)) s.inFlight = false; // устройство потеряно — ответа не будет
            return false;
        }
        std::array<UINT64, kMarks * 2 + 1> t{};
        for (int i = 0; i < s.count; ++i) {
            while ((hr = dev_->ctx->GetData(s.stamps[i].Get(), &t[i], sizeof(UINT64), flags)) == S_FALSE && wait) Sleep(0);
            if (hr != S_OK) {
                if (FAILED(hr)) s.inFlight = false;
                return false; // метки ещё в пути (не бывает: Disjoint готов после них) — спросить позже
            }
        }
        s.inFlight = false;
        if (dj.Disjoint || !dj.Frequency || s.count < 2) {
            ++disjoint_;
            return false;
        }
        s.result = Result{};
        s.result.frame = s.frame;
        const double k = 1000.0 / (double)dj.Frequency;
        int lastEnd = 0;
        for (int i = 1; i < s.count; ++i) {
            const int slot = s.slots[i];
            if (slot < 0 || s.slots[i - 1] != -1) continue; // пара «начало → конец»
            const double ms = t[i] > t[i - 1] ? (double)(t[i] - t[i - 1]) * k : 0.0;
            if (slot < kSlots) s.result.parts[slot] += ms;
            s.result.total += ms;
            lastEnd = i;
        }
        s.result.span = lastEnd > 0 && t[lastEnd] > t[0] ? (double)(t[lastEnd] - t[0]) * k : 0.0;
        return true;
    }

    Device* dev_ = nullptr;
    std::array<Slot, kRing> ring_;
    Slot* open_ = nullptr;
    int next_ = 0;
    int disjoint_ = 0, waits_ = 0;
};

} // namespace tahoe
