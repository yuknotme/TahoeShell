#pragma once
#include "core/Config.h"
#include "render/Surface.h"

#include <atomic>
#include <thread>

namespace tahoe {

// «Джинн» при сворачивании окна (как в macOS): снимок окна вытягивается в воронку к своему месту в Dock
// и втягивается в него. Отдельное окно, прозрачное для мыши, — сразу под Dock (setUnder): как у Mac, окно уходит под
// стекло Dock, а сквозь стекло видна его размытая часть (drawInto — в фон стекла). Картинка — сетка с текстурой кадра
// окна, вершины считаются на CPU каждый кадр (сетка маленькая), рисует D3D11; края сетки сглажены в шейдере.
class GenieEffect {
public:
    void init(Device& dev, Config& cfg, std::function<void()> requestFrame);
    HWND window() const { return hwnd_; } // окно картинки (стоит сразу под Dock — setUnder)
    void destroy();

    // frame — кадр окна (копия, которой владеет эффект), crop — видимая часть окна в пикселях кадра,
    // from — где окно стояло на экране, to — место в Dock (экранные координаты), edge — у какого края Dock: воронка
    // течёт к нему (вниз, влево или вправо), window — само окно. Первый кадр рисуется сразу.
    void start(ComPtr<ID3D11Texture2D> frame, const RECT& crop, const RECT& from, const RECT& to, DockEdge edge = DockEdge::Bottom,
               HWND window = nullptr);
    // Обратно — окно разворачивают из Dock: картинка вытекает из места from в Dock к месту окна to, а само окно
    // разворачивается в самом конце, точно под последним кадром (atEnd), — анимации Windows у него на это время
    // выключены. Чужое окно не спрятать, пока идёт своя анимация (DWMWA_CLOAK — отказ), поэтому окно ждёт свёрнутым
    // atGone — картинка уходит (окно нарисовало своё содержимое): зовётся перед тем, как спрятать её
    bool startReverse(ComPtr<ID3D11Texture2D> frame, const RECT& crop, const RECT& to, const RECT& from, DockEdge edge, HWND window,
                      std::function<void()> atEnd, std::function<void()> atGone = {});
    // Развёрнутое окно уже нарисовало своё содержимое (Dock: свежий кадр захвата — не сплошной цвет) — картинку можно убирать
    void setRevealReady() { revealReady_ = true; }
    bool active() const { return active_; }
    bool visible() const { return active_ || prepared_; }
    // Кадр текущего «Джинна» (Dock хранит его с миниатюрой — для обратного «Джинна»)
    const ComPtr<ID3D11Texture2D>& frame() const { return frame_; }
    const RECT& crop() const { return crop_; }
    bool tick(double dt);
    void render();
    // Окно эффекта держится сразу под этим окном (визуальное окно Dock)
    void setUnder(HWND window) { under_ = window; }
    // Текущий кадр «Джинна» — в чужую цель (фон стекла Dock); target — где эта цель на экране. false — рисовать нечего
    bool drawInto(ID3D11RenderTargetView* rtv, UINT w, UINT h, const RECT& target);

    // [M] Окно вот-вот свернут (нажали его кнопку «Свернуть», Win+↓, наше «Скрыть»). Анимации DWM окна выключаются
    // заранее: во время сворачивания (HSHELL_GETMINRECT) уже поздно — Windows успевает начать растворение окна на месте,
    // и оно ~0.2 с просвечивало там, где воронка уже сузилась. Опыт: выключенные хотя бы за миг до ShowWindow — окно
    // исчезает сразу. Но тогда и «Джинн» начинается позже, по асинхронному EVENT_SYSTEM_MINIMIZESTART, — окно
    // мигало (пропадало на кадр до первого кадра «Джинна», заметил пользователь). Поэтому картинка окна показывается
    // заранее, на его же месте («ожидание»): окно исчезает под ней, и «Джинн» продолжается из неё (launch).
    // area — куда «Джинн» дотянется (Dock), чтобы окно эффекта потом не менять. Не свернули к сроку — картинка уходит,
    // анимации возвращаются (expirePrepared)
    // waitShown — вернуться, когда картинка уже на экране (своё «Скрыть» сворачивает сразу следом); окну, которое уже
    // свернулось, ждать нечего
    bool prepare(HWND window, ComPtr<ID3D11Texture2D> frame, const RECT& crop, const RECT& from, const RECT& area, DWORD timeoutMs,
                 bool waitShown = true);
    // Окно эффекта — заранее на месте активного окна (Dock::armMinimize): если его свернут без предупреждения, картинке
    // останется только нарисоваться. [M] --genie-lab: окно исчезает через 7–10 мс после ShowWindow, Dock узнаёт об этом
    // через ~4 мс, а перестановка окна эффекта и новый размер его цепочки кадров съедали ещё несколько — кадр-два без окна
    void stage(const RECT& from, const RECT& area);
    void trimIdle();
    void unstage(); // активного окна нет — окно эффекта прячется совсем (полноэкранная программа и т. п.)
    // [M] Картинка активного окна — заранее нарисована в окне эффекта, но не показана (Dock::refreshStandBy). Окно,
    // свёрнутое без предупреждения, исчезает через 8–10 мс после ShowWindow, а Windows сообщает о сворачивании через
    // 4–6 мс: на рисование в запасе 2–5 мс, и в половине прогонов --genie-lab выходил кадр без окна. Готовую картинку
    // показать — одна команда композитору (showStandBy)
    bool standBy(HWND window, ComPtr<ID3D11Texture2D> frame, const RECT& crop, const RECT& from, const RECT& area);
    bool showStandBy(HWND window, DWORD timeoutMs); // показана — окно в ожидании, как после prepare()
    HWND standingBy() const { return standBy_; }
    // The pre-rendered DComp surface is independent. Only its hidden source texture may be
    // refreshed in place, and only while it still belongs to this exact standby presentation.
    ComPtr<ID3D11Texture2D> standbyTarget(HWND window,const RECT& shown) const;
    const char* standByFailure() const { return standByWhy_; } // почему последний standBy() не нарисовал (журнал)
    // Поток сторожа (EVENT_SYSTEM_MINIMIZESTART, сдвиг окна в свёрнутое): окно со своей картинкой наготове свернулось —
    // показать её сразу
    void onWatchedMinimize(HWND hwnd);
    // Поток сторожа: окно с подкладкой сдвинули, спрятали, закрыли — подкладку прочь (свернулось — onWatchedMinimize)
    void onWatchedChange(HWND hwnd);
    // [M] Подкладка: картинка активного окна (та, что наготове) — ещё и в окне прямо под ним по порядку окон. Пока окно на
    // месте, её не видно; исчезнет окно — в том же кадре композитора открывается она. Свернули без предупреждения (своя
    // кнопка программы — Discord, Steam): Windows убирает окно с экрана раньше, чем сообщает об этом, и картинка,
    // показанная по событию, опаздывала на кадр — --genie-lab, за окном рабочий стол: 3 сворачивания из 10, и даже по
    // самому раннему событию (сдвиг окна в свёрнутое) — 1 из 10. Кладётся при нажатии там, где у программ свои кнопки
    // (Dock::underlayPress): до сворачивания ещё десятки мс. Окно закрыли, сдвинули, спрятали — сторож тут же убирает её
    // (худшее — её видно ещё кадр после того, как окно ушло само: глазу это незаметно, в отличие от мигания посреди окна);
    // не свернули — убирается после отпускания. Окнам, сквозь которые видно то, что под ними (WS_EX_LAYERED, окно своей
    // формы, акрил), — не кладётся
    bool underlay(HWND window);
    // Убрать подкладку. Окно над ней уже свернулось, а картинку «Джинна» ещё не показали — не трогать: иначе кадр без окна
    // и без картинки (её уберёт показ картинки или settleUnderlay)
    void dropUnderlay();
    void settleUnderlay(HWND hwnd); // окно свернулось и всё разобрано (Dock::onMinimizeStart) — подкладку прочь в любом случае
    // Обратный «Джинн»: когда (QPC) окно развернули под последним кадром и когда картинку убрали (--genie-lab)
    int64_t reverseRevealAt() const { return reverseRevealAt_; }
    int64_t reverseHiddenAt() const { return reverseHiddenAt_; }
    HWND underlaid() const { return underlayFor_.load(); }
    bool underlayShown() const { return surface_.mirrorVisible(); }
    const char* underlayFailure() const { return underlayWhy_; } // почему последний underlay() не положил (журнал)
    // Поток окон, после разбора сворачивания окна: сторож показал его картинку, а «Джинн» из неё не пошёл — убрать
    void settleFastShow(HWND hwnd);
    void setWatchNotify(HWND window) { watchNotify_ = window; } // сюда — WM_APP_GENIE_WATCHED (Dock: страховка)
    bool shownByWatch() const { return shownByWatch_; } // последнюю картинку наготове показал сторож (журнал)
    int64_t watchShownAt() const { return fastShownAt_; } // когда (QPC; проверка --genie-lab)
    // Сколько заняли части последнего prepare(), мс: окно эффекта на место, ожидание цепочки кадров, рисование, Present,
    // показ окна (журнал сворачиваний без предупреждения)
    const double* lastTiming() const { return timing_; }
    bool launch(HWND window, const RECT& to, DockEdge edge); // подготовленное окно свернулось: «Джинн» к месту to
    void extendPrepared(DWORD timeoutMs);                    // отпустили кнопку: ждать сворачивания не дольше этого
    void cancelPrepared();
    bool expirePrepared(); // true — ещё ждём сворачивания
    HWND prepared() const { return prepared_; }
    const RECT& preparedFrom() const { return from_; } // где окно в ожидании стоит на экране
    bool tookPrepared() const { return tookPrepared_; } // последний «Джинн» — из ожидания (самопроверка)
    // [M] Активное окно (Dock::armMinimize, при каждой его смене): анимации Windows у него выключены всё время, пока оно
    // активное. Свернуть окно можно чем угодно — кнопкой, которую программа рисует сама (Discord, Steam: WM_NCHITTEST
    // там — HTCLIENT, не HTMINBUTTON), её сочетанием клавиш, самой программой; заранее об этом не узнать, а выключенные
    // во время сворачивания — поздно: Windows ~0.2 с растворяет окно на месте, и этот «призрак» видно вокруг воронки
    // (видео пользователя). Так «призрака» нет ни у какой программы. nullptr — ни у какого окна
    void arm(HWND window);
    HWND armed() const { return armSuspended_ ? nullptr : armed_; }
    // Активное окно разворачивают, возвращают размер, прилепляют к краю — это анимирует Windows: её анимации у него — на
    // время включить (Dock::suspendArm). Свернуть его в это время — как неподготовленное окно (растворение Windows)
    void suspendArm(HWND window);
    void resumeArm();
    bool armSuspended() const { return armSuspended_; }

private:
    static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);
    bool ensureWindow(const RECT& bounds);
    bool ensurePipeline();
    float progress() const; // 0…1 — доля «Джинна» (в ожидании — 0)
    void buildMesh(float t, const RECT& target, std::vector<float>& verts) const;
    bool draw(ID3D11RenderTargetView* rtv, UINT w, UINT h, const RECT& target);
    bool renderFrame(bool wait);
    void showWithFrame(); // показать картинку эффекта — только с уже нарисованным кадром
    void hideWindow();    // убрать картинку (окно прячется, если не stage), оставив в цепочке пустой кадр
    void restoreTransitions();

    Device* dev_ = nullptr;
    Config* cfg_ = nullptr;
    std::function<void()> requestFrame_;
    HWND hwnd_ = nullptr;
    HWND under_ = nullptr;
    Surface surface_;
    RECT bounds_{};
    ComPtr<ID3D11Texture2D> frame_;
    ComPtr<ID3D11ShaderResourceView> frameSrv_;
    RECT crop_{}, from_{}, to_{};
    float radius_ = 0; // скругление углов окна на экране, px (cornerRadius): по нему обрезаются углы картинки
    float exponent_ = 2; // форма угла: 2 — дуга (Windows 11), больше — суперэллипс окон оболочки («непрерывный» угол)
    DockEdge edge_ = DockEdge::Bottom;
    double time_ = 0;
    bool active_ = false;
    bool reverse_ = false;            // окно разворачивают: время идёт от конца к началу
    std::function<void()> atEnd_;     // обратный «Джинн» доиграл — развернуть окно
    std::function<void()> atGone_;    // его картинка уходит
    HWND reverseWindow_ = nullptr;
    double shownFor_ = 0;             // сколько окно уже развёрнуто под последним кадром
    bool revealReady_ = false;        // …и уже нарисовало своё содержимое (setRevealReady)
    HWND transitionsOff_ = nullptr; // окно, у которого на время «Джинна» выключены анимации DWM
    HWND prepared_ = nullptr;       // окно в ожидании: анимации DWM выключены, его картинка — на его месте
    HWND armed_ = nullptr;          // активное окно: анимации DWM выключены, пока оно активное (arm)
    bool armSuspended_ = false;     // …но сейчас включены (suspendArm)
    ULONGLONG preparedUntil_ = 0;
    bool tookPrepared_ = false;
    bool dirty_ = false;
    bool staged_ = false; // окно эффекта показано, пустое, на месте активного окна (stage)
    HWND standBy_ = nullptr; // чья картинка нарисована в цепочке кадров наготове (standBy)
    void dropStandBy();
    // Сторож сворачиваний (свой поток): чью картинку наготове он может показать сам и какую уже показал
    std::atomic<HWND> fastWindow_{nullptr}, fastShown_{nullptr};
    std::atomic<int64_t> fastShownAt_{0};
    HWND watchNotify_ = nullptr;
    bool shownByWatch_ = false;
    std::thread watch_;
    DWORD watchThread_ = 0;
    HWND watchPosted_ = nullptr; // за чьими сдвигами сторожу уже велено следить
    HWND underlay_ = nullptr;                // окно подкладки (underlay)
    std::atomic<HWND> underlayFor_{nullptr}; // под каким окном она лежит
    const char* underlayWhy_ = nullptr;
    int64_t reverseRevealAt_ = 0, reverseHiddenAt_ = 0;
    void startWatch();
    void stopWatch();
    const char* standByWhy_ = nullptr;
    double timing_[5] = {};
    int64_t timingMark_ = 0;
    void mark(int slot); // timing_[slot] — мс с прошлой отметки
    // Конвейер
    ComPtr<ID3D11VertexShader> vs_;
    ComPtr<ID3D11PixelShader> ps_;
    ComPtr<ID3D11InputLayout> layout_;
    ComPtr<ID3D11Buffer> vb_, ib_, cb_;
    ComPtr<ID3D11SamplerState> sampler_;
    ComPtr<ID3D11BlendState> blend_;
    ComPtr<ID3D11RasterizerState> raster_;
    UINT indexCount_ = 0;
};

} // namespace tahoe
