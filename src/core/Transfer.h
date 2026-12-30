#pragma once
#include "common.h"

namespace tahoe {
struct DownloadItem {
    std::wstring key;      // остаётся прежним при переименовании временного файла
    std::wstring name;     // пусто, пока браузер не сообщил имя
    std::wstring path;     // только у готового файла
    uint64_t bytes=0;
    ULONGLONG changedAt=0; // 0 для остатков прежних загрузок
    bool done=false,gone=false;
    uint64_t total=0;
    double perSecond=0;
    bool steam=false;
    int rowId=0;           // только в UI, нажатие остаётся у того же файла
    bool known() const { return total>0 && bytes<=total; }
    float fraction() const { return known()?float(double(bytes)/total):0.f; }
    double rate(ULONGLONG now) const {
        if (done || gone || now<changedAt || now-changedAt>(steam ? 16000 : 4500)) return 0;
        return std::isfinite(perSecond) && perSecond>0 ? perSecond : 0.;
    }
    int remaining(ULONGLONG now) const {
        const auto speed=rate(now);
        if (!known() || bytes==total || speed<=0) return -1;
        const auto estimate=std::ceil(double(total-bytes)/speed);
        return estimate>0 && estimate<=359999 ? int(estimate) : -1;
    }
};

// Use monotonic time and observed growth only. A shrinking file or long stall starts a new interval.
struct TransferRate {
    uint64_t bytes=0;
    ULONGLONG at=0;
    double rate=0;
    void sample(DownloadItem& item,ULONGLONG now) {
        const auto maxGap=item.steam?90000u:5000u;
        if (!at || now<at || now-at>maxGap || item.bytes<bytes) {
            bytes=item.bytes;at=now;rate=0;
        } else if (now-at>=240 && item.bytes>bytes) {
            const double seconds=(now-at)*.001;
            const double speed=(item.bytes-bytes)/seconds;
            const double weight=rate>0?1.-std::exp(-seconds/2.2):1.;
            rate+=weight*(speed-rate);
            bytes=item.bytes;at=now;
        }
        item.perSecond=rate;
    }
};

struct TransferSummary {
    int count=0;
    uint64_t bytes=0,total=0;
    double rate=0;
    bool incomplete=false;
    void add(const DownloadItem& d,ULONGLONG now) {
        ++count;
        if (!d.known() || d.total>UINT64_MAX-total || d.bytes>UINT64_MAX-bytes) incomplete=true;
        bytes+=std::min(d.bytes,UINT64_MAX-bytes);
        total+=std::min(d.total,UINT64_MAX-total);
        rate+=d.rate(now);
    }
    bool known() const {return count && total && !incomplete;}
    float fraction() const {return known()?float(double(bytes)/total):0.f;}
};
} // namespace tahoe
