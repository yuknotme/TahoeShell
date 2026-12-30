#pragma once
#include "design/Design.h"
#include "platform/IconLoader.h"
#include "ui/TahoeWindow.h"

namespace tahoe {

// «Свойства» (Get Info Finder) [M] rec17: заголовок «Имя — свойства» со значком; шапка — значок 32, имя и размер,
// «Изменен: Сегодня, 22:25»; разделы с треугольником: «Основные» (тип, размер с размером на диске и числом объектов —
// у папки считается в фоне, где лежит, даты; флажки «Защита» — «только чтение» Windows — и «Скрытый»), «Подробнее»
// (последнее открытие, размеры картинки, длительность, версия), «Просмотр» (превью Windows), «Общий доступ и права
// доступа» (кто и что может — из ACL; «Изменить…» — вкладка «Безопасность» Windows). Внизу — «Свойства Windows…»
class InfoWindow : public TahoeWindow {
public:
    InfoWindow() {
        windowTitle = L"Свойства";
        titleRaw_ = true; // «<имя> — свойства»: шаблон переведён, внутри — имя файла
    }
    void setAppWindow(HWND app) { app_ = app; }
    // Открыть (или вывести вперёд, если уже открыто для этого объекта) у точки at
    void openFor(const std::wstring& parsing, const MonitorInfo& monitor, POINT at);
    const std::wstring& target() const { return parsing_; }

    // Данные (собирает фоновый поток)
    struct Access {
        std::wstring name, rights;
        bool me = false, group = false;
    };
    struct Data {
        std::wstring name, kind, path, where;
        bool folder = false, fileSystem = false, readOnly = false, hidden = false;
        uint64_t bytes = 0, onDisk = 0, objects = 0;
        bool sizeKnown = false, sizeDone = false;
        FILETIME created{}, modified{}, accessed{};
        std::vector<std::pair<std::wstring, std::wstring>> details; // «Размеры:», «Длительность:»…
        std::vector<Access> access;
        std::wstring accessSummary;
        IconImage icon, preview;
    };

protected:
    void drawBody(ID2D1DeviceContext* d2d, float a) override;
    bool bodyMouse(UINT msg, POINT p) override;
    void onHide() override;
    void onRelocated(Backdrop* b) override { TahoeWindow::onRelocated(b); relayout(); }

private:
    struct Line {          // строка раздела: подпись справа до колонки, значение слева (с переносом)
        std::wstring label, value;
        float y = 0, h = 0;
    };
    struct Section {
        std::wstring title;
        bool open = true;
        float y = 0, h = 0; // заголовок раздела
        float bodyH = 0;    // содержимое (если открыт)
    };
    void load();                       // фоновый поток: всё, кроме размера папки, затем размер
    void apply(Data d, uint64_t gen);  // поток интерфейса
    void relayout();                   // строки, разделы, высота окна
    std::wstring sizeLine() const;
    std::wstring headerSize() const;
    void toggleAttribute(DWORD attr, bool on);
    void postUi(std::function<void()> fn);
    ComPtr<IDWriteTextLayout> wrapped(const Font& f, const std::wstring& text, float width);

    HWND app_ = nullptr;
    std::wstring parsing_;
    Data data_;
    uint64_t gen_ = 0;
    std::shared_ptr<std::atomic<bool>> cancel_; // папку больше не считаем (окно закрыли или открыли для другого)
    ComPtr<ID2D1Bitmap> icon_, preview_;
    Section sections_[4]{{L"Основные:"}, {L"Подробнее:"}, {L"Просмотр:"}, {L"Общий доступ и права доступа:"}};
    std::vector<Line> general_, details_;
    float checksY_ = 0, accessY_ = 0, previewY_ = 0, buttonY_ = 0, contentH_ = 0;
    RectF readOnlyBox_, hiddenBox_, editAccess_, windowsProps_;
    int pressed_ = -1; // 0..3 — раздел, 10 — «Защита», 11 — «Скрытый», 12 — «Изменить…», 13 — «Свойства Windows…»
};

} // namespace tahoe
