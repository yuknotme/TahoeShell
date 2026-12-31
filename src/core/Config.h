#pragma once
#include "common.h"
#include "core/Json.h"
#include "core/DesktopLayout.h"
#include "core/CloseMotion.h"
#include "core/MotionPaths.h"
#include "core/ImmersiveInsets.h"
#include "core/Spring.h"
#include "settings/PrefsTheme.h"
#include "ui/FrameTheme.h"

#include <array>

namespace tahoe {

// Параметры стекла (docs/tahoe-reference.md → «Liquid Glass — как устроено»)
struct GlassStyle {
    Color tint{1, 1, 1, 0.15f};
    float saturation = 1.15f;
    float brightness = 0.0f;
    float blur = 1.5f;            // pt
    float blurRatio = 0.0f;       // > 0 — у крупных форм размытие не меньше этой доли меньшей стороны [M] Пункт управления
    float bezel = 12.0f;          // ширина выпуклой кромки, pt
    float thickness = 12.0f;      // толщина стекла, pt (чем толще — тем сильнее линза)
    float ior = 1.5f;             // показатель преломления
    float refraction = 1.0f;      // множитель к физическому смещению (1 — как по Снеллу)
    // Профиль линзы [M] Dock Tahoe (reference/user/mac/video, docs/tahoe-reference.md → «Стекло Dock»): смещение у края
    // держится «полкой» на первых lensPlateau·bezel px, затем быстро гаснет к концу кромки. 0 — профиль Снелла (kube.io)
    int lensProfile = 0;          // 0 — выпуклый сквиркл по Снеллу, 1 — «полка», 2 — плавный (1 − smoothstep): Dock [M],
                                  // 3 — таблица lensTable [M] (Пункт управления на тестовых обоях)
    float lensPlateau = 0.45f;    // доля кромки с полным смещением (профиль «полка»)
    // Профиль «таблица»: смещение / смещение у края для x = 0 (край) … 1 (конец кромки) через равные шаги.
    // Смещение у края — thickness (pt); у этого профиля оно не ограничено половиной формы: стекло Tahoe у края
    // берёт картинку с другой половины плитки (как стеклянный стержень — у краёв она перевёрнута)
    std::array<float, 64> lensTable{};
    int lensTableSize = 0;
    // Доли от меньшей стороны формы: > 0 — кромка и толщина растут вместе с формой (у Dock [M] bezel 0.18·h, D 0.21·h)
    float bezelRatio = 0.0f;
    float thicknessRatio = 0.0f;
    float bezelMax = 0.0f;        // > 0 — кромка из bezelRatio не шире этого (pt) [M] Пункт управления: 0.3·h, не больше 24
    // > 0 — у угла, скруглённого меньше lensCorner·кромки, глубина и направление линзы — по «мягкому минимуму» расстояний
    // до двух сторон: у настоящего SDF по диагонали такого угла «шов» и острый внутренний угол сжатых полос [M]
    float lensCorner = 0.0f;
    // «Ясность» [M]: Mac оставляет под стеклом ~25 % почти резкого фона (линии в 1 px видны при размытии ~4 px)
    float clarity = 0.0f;         // доля резкого слоя
    float clarityBlur = 2.0f;     // размытие резкого слоя, pt
    float rimFromGlass = 0.0f;    // 1 — кромка «экраном» поверх цвета стекла [M] Dock; 0 — поверх фона за краем (Пункт управления)
    float chroma = 0.0f;          // хроматическая аберрация (доля смещения); [M] у Dock Tahoe цветной каймы нет
    float specular = 0.25f;       // направленный блик
    float lightAngle = -60.0f;    // градусы, 0 = справа, -90 = сверху
    float rim = 0.22f;            // ровная светлая кромка
    float rimWidth = 1.0f;        // pt
    float innerGlow = 0.0f;
    Color outline{0, 0, 0, 0};    // тонкий контур снаружи (у меню в светлой теме — тёмный)
    float outlineWidth = 1.0f;    // pt
    // Кромка Tahoe [M]: линия цвета фона (насыщеннее и ярче), сила зависит от угла к свету
    float rimSaturation = 1.8f;   // насыщенность фона в кромке
    float rimBase = 0.15f;        // сила кромки на «тёмной» диагонали (доля от максимума)
    float rimPower = 1.5f;        // как быстро сила растёт к направлению света
    float innerLine = 0.03f;      // тонкая тёмная линия сразу внутри кромки
    float rimLod = 0.5f;          // размытие фона, из которого берётся цвет кромки (mip)
    float rimScreen = 0.0f;       // 0 — свет кромки прибавляется к цвету фона, 1 — «экраном» (над чёрным — светлая линия)
    // Кромка «плюсом» (plus-lighter) — основа кромки × (1 + rimPlus): цвет стекла сложен сам с собой. [M] Боковая панель
    // «Системных настроек» Mac (тёмное, несжатые снимки над тремя обоями): в sRGB кромка ровно вдвое ярче стекла рядом по
    // каждому каналу — над фиолетовыми обоями фиолетовая, над синими синяя
    float rimPlus = 0.0f;
    // Кромка-свет [M] Dock в тёмном оформлении (снимки Mac 31.10.2026, двое обоев, верх и низ плашки): к цвету стекла прибавляется
    // rimLight с оттенком стекла (rimLightWhite — доля белого, остальное — цвет стекла по самому яркому каналу), тем слабее,
    // чем ярче стекло (rimLightFade). 0 — кромка по формулам выше
    float rimLight = 0.0f, rimLightWhite = 0.5f, rimLightFade = 0.0f;
    // Подъём тёмного: над чёрным стекло светлеет на lift, с ростом яркости фона добавка гаснет (ширина liftWidth)
    float lift = 0.0f, liftWidth = 0.12f;
    // Вибрантность: > 0 — насыщенность добавляется тем сильнее, чем бледнее цвет (степень); 0 — ровно для всех цветов
    float vibrance = 0.0f;
    // Адаптивность: яркость под стеклом сжимается к adaptTarget на долю adaptAmount
    float adaptTarget = 0.40f;
    float adaptAmount = 0.0f;
    // [M] Mac пользователя, Пункт управления над синими обоями: тёмный фон (яркость 0.3) поднимается к 0.4 почти целиком,
    // причём добавкой серого (насыщенность падает 0.89 → 0.80), а светлый сжимается лишь на adaptAmount
    float adaptAmountDark = -1.0f;    // сила подъёма тёмного фона; < 0 — как adaptAmount
    float shadowRadius = 12.0f;
    float shadowSigma = 0, shadowSpread = 0; // > 0 — гауссова тень с этим σ (pt), контур шире формы на spread (pt, < 0 — уже)
    float shadowOpacity = 0.10f;
    float shadowOffsetY = 3.0f;
    // Материал окна [M] (галерея «Изменить элементы управления» Tahoe над обоями Mac пользователя): размытые обои
    // в CIELAB — светлота сжимается в светлый диапазон L' = labScale·L + labOffset, хрома ×labChroma, оттенок
    // сдвигается на (labTintA, labTintB). Синий под окном так становится лавандовым, как у Mac. labScale ≤ 0 — выкл.
    float labScale = 0.0f, labOffset = 0.0f, labChroma = 1.0f, labTintA = 0.0f, labTintB = 0.0f;
    // [M] тёмное меню Tahoe (rec17–19): насыщенный фон просвечивает ярче — L' += labChromaLight·C (C — хрома фона)
    float labChromaLight = 0.0f;
    // Окрашивание обоями [M] (Spotlight Tahoe, запись Mac пользователя): к оттенку стекла (a, b в CIELAB) прибавляется
    // доля regionTint оттенка обоев под всем окном — среднего цвета в круге regionBlur pt (0 — размер формы). Над
    // тёплыми обоями стекло теплее даже над их чёрными участками, над синими — синее
    float regionTint = 0.0f, regionBlur = 0.0f;
    // Край окна [M] (несжатые снимки «Системных настроек» c-00.22.47…25.42): обои окрашивают стекло окна только «из-за
    // края» — доля гауссова пятна edgeSigma (pt) вокруг точки, попавшая за окно (GlassShape::edgeRect); внутри стекло
    // сходится к цвету «сердцевины» edgeL/edgeA/edgeB (CIELAB). edgeSigma ≤ 0 — выкл.
    float edgeSigma = 0.0f, edgeL = 0.0f, edgeA = 0.0f, edgeB = 0.0f;
};

struct Palette {
    Color dot{1, 1, 1, 0.62f};
    Color separator{1, 1, 1, 0.22f};
    Color tooltipText{1, 1, 1, 0.92f};
    Color plateTop{0.2f, 0.2f, 0.2f, 1};
    Color plateBottom{0.07f, 0.07f, 0.07f, 1};
    Color menuText{1, 1, 1, 0.88f};
    Color menuSecondary{1, 1, 1, 0.5f};
    Color menuDisabled{1, 1, 1, 0.28f};
    Color menuSeparator{1, 1, 1, 0.12f};
    Color menuHighlight{0.086f, 0.365f, 0.73f, 1}; // выбранный пункт меню [M] rec19 (тёмное) — приглушённее акцента
    Color accent{0.04f, 0.52f, 1.0f, 1};
    Color accentText{1, 1, 1, 1};
    // Системный синий в роли акцента — «включено» в Пункте управления, курсор ввода: при другом акценте — его цвет
    // (blue ниже остаётся настоящим синим — для значков)
    Color tint{0, 0.533f, 1, 1};
    Color windowBackground{0.12f, 0.12f, 0.13f, 1};
    Color sidebar{0.17f, 0.17f, 0.18f, 1};
    Color group{0.17f, 0.17f, 0.18f, 1};
    Color control{0.32f, 0.32f, 0.34f, 1};          // выключенный переключатель, поле поиска, флажок
    Color button{0.25f, 0.25f, 0.26f, 1};           // кнопка и кружок кнопки выбора в группе строк
    Color groupSeparator{1, 1, 1, 0.07f};           // линия между строками группы
    Color pinBar{0.15f, 0.15f, 0.16f, 0.94f}; // закреплённый снимок: подложка «×» и подписи масштаба
    Color toolbarButton{0.22f, 0.22f, 0.235f, 1};   // кнопки панели инструментов окна («назад / вперёд»)
    // «Разметка» снимка (ui/MarkupWindow): поле под картинкой, плашка выбранного инструмента и наведения, плашка снизу
    Color trafficInactive{0.30f, 0.30f, 0.31f, 1};  // светофор окна не в фокусе
    // Выделенный текст в поле ввода (ui/TextEdit.h): в окне в фокусе — оттенок акцента, не в фокусе — серый
    Color textSelection{0.247f, 0.388f, 0.545f, 1}, textSelectionInactive{0.275f, 0.275f, 0.275f, 1};
    // Стеклянная (зажатая) ручка ползунка — одна на всю оболочку (ui/Slider.h): белая середина и бока (edge — с мягким
    // спадом внутрь), кромка 1 px внутри по низу (rimLight) и справа (rimSide), снаружи по верху (rimShade), свечение
    // или тень под стеклом (glow). Значения по умолчанию — тёмного оформления [M] s8 #462
    Color knobGlassFill{1, 1, 1, 0.085f}, knobGlassEdge{1, 1, 1, 0.28f}, knobGlassRimLight{1, 1, 1, 0.22f};
    Color knobGlassRimSide{1, 1, 1, 0}, knobGlassRimShade{0, 0, 0, 0.05f}, knobGlassGlow{1, 1, 1, 0.05f};
    // Системные цвета macOS 26 (NSColor.system*) и иерархия подписей (labelColor …)
    Color label{0, 0, 0, 0.85f}, secondaryLabel{0, 0, 0, 0.5f}, tertiaryLabel{0, 0, 0, 0.25f}, quaternaryLabel{0, 0, 0, 0.1f};
    Color blue{0, 0.533f, 1, 1}, red{1, 0.22f, 0.235f, 1}, orange{1, 0.553f, 0.157f, 1}, yellow{1, 0.8f, 0, 1};
    Color green{0.204f, 0.78f, 0.349f, 1}, mint{0, 0.784f, 0.702f, 1}, teal{0, 0.765f, 0.816f, 1}, cyan{0, 0.753f, 0.91f, 1};
    Color indigo{0.38f, 0.333f, 0.961f, 1}, purple{0.796f, 0.188f, 0.878f, 1}, pink{1, 0.176f, 0.333f, 1};
    Color brown{0.675f, 0.498f, 0.369f, 1}, gray{0.557f, 0.557f, 0.576f, 1};
};

// Типографика Apple: стиль текста HIG (кегль/строка/толщина, pt)
struct TextStyleSpec {
    float size = 13, lineHeight = 16;
    int weight = 400;
};

struct TypographyTheme {
    std::vector<std::wstring> textFamilies{L"SF Pro Text", L"SF Pro", L"Segoe UI Variable Text", L"Segoe UI"};
    std::vector<std::wstring> displayFamilies{L"SF Pro Display", L"SF Pro", L"Segoe UI Variable Display", L"Segoe UI"};
    std::vector<std::wstring> symbolFamilies{L"SF Pro"};
    // Переменный шрифт (как системный шрифт macOS 26): если есть — вместо Text/Display
    bool variable = false;
    std::vector<std::wstring> variableFamilies{L"SF Pro"};
    float opticalSizeMin = 17, opticalSizeMax = 28; // ось opsz SF Pro
    float displayFrom = 20;       // с этого кегля — SF Pro Display
    bool tracking = true;         // трекинг Apple по таблице
    std::vector<std::pair<float, float>> trackingTable; // (кегль pt, трекинг pt)
    // Растеризация текста: CoreText — без хинтинга, смешивание без гамма-коррекции и усиления контраста
    float gamma = 1.8f;
    float enhancedContrast = 0.0f;
    bool gridFit = false;
    // LargeTitle … Caption2 (порядок как в enum TextStyle)
    TextStyleSpec styles[11] = {{26, 32, 400}, {22, 26, 400}, {17, 22, 400}, {15, 20, 400}, {13, 16, 700}, {13, 16, 400},
                                {12, 15, 400}, {11, 14, 400}, {10, 13, 400}, {10, 13, 400}, {10, 13, 500}};
};

struct MenuBarTheme {
    float height = 29;
    float fontSize = 13;
    std::wstring logoGlyph = L"\xF8FF";
    float logoFontSize = 16;
    float leftInset = 9.5f;
    float itemPaddingH = 11;
    float rightInset = 9;
    float statusSpacing = 11.5f;
    float spotlightSymbol = 12.6f;     // magnifyingglass, кегль
    float controlCenterSymbol = 13.5f; // switch.2, кегль
    bool trayMonochrome = true;        // значки приложений — одноцветные, как в macOS
    bool trayTemplateMono = true;      // в цветном режиме одноцветные значки (белые/чёрные рисунки) всё равно красятся
                                       // цветом текста, как «шаблоны» macOS: белый значок на светлой строке иначе теряется
    float trayDetail = 0.55f;          // сколько рисунка значка сохраняется в маске (0 — сплошной силуэт)
    float trayIconSize = 16;
    float highlightHeight = 22;
    float highlightRadius = 11;
    float activePaddingH = 16.5f;      // капсула активного значка: поля от «чернил»
    bool glassBackground = false;
    float highlightOnLight = 0.07f;
    float highlightOnDark = 0.17f;
    float topGradient = 0.22f;
    float topGradientHeight = 1.6f;
    float textShadow = 0.18f;
    float darkTextAbove = 0.78f;       // [M] оранжевые обои Mac пользователя (яркость 0.61) — белый текст; линейка 0.88 — чёрный
    float lightTextBelow = 0.66f;
    float textToneJump = 0.12f;        // скачок яркости фона больше этого (смена обоев, окно) — решаем заново по середине
    // «Погружение» (theme.immersive): строка меню над развёрнутым окном — его верх, растянутый вверх столбец в столбец.
    // Берутся строки окна, начиная с immersiveSample pt под строкой меню (рамку окна пропустить), immersiveRows pt,
    // сглаженные по горизонтали на ±immersiveSpread pt; immersiveReject — допуск по цвету: буквы и значки заголовка окна
    // (дальше от цвета фона окна) не в счёт, полос не дают
    float immersiveSample = 2, immersiveRows = 5, immersiveSpread = 48, immersiveReject = 0.12f;
    CaptionMetrics caption;
    std::wstring dateFormat = L"ddd, d MMM";
    // Язык названий дней и месяцев: "auto" — как у Mac, язык интерфейса (у нас — TahoeShell); "" — регион Windows.
    // 12- или 24-часовое время — всегда как в Windows
    std::wstring dateLocale = L"auto";
    bool allMonitors = true;
    // «Автоматически скрывать и показывать строку меню» (как у macOS): "always" — всегда (место под строку не
    // резервируется), "desktop" — когда активен рабочий стол, "fullscreen" — в полноэкранной программе, "never" — никогда
    std::string autohide = "fullscreen";
    // «Недавние документы, приложения и серверы»: сколько в каждом разделе «Недавних объектов» (0 — нет);
    // recentClearedAt — «Очистить меню»: что открыто раньше (секунды FILETIME), не показывается
    int recentItems = 10;
    double recentClearedAt = 0;
    // Элементы управления в строке меню (галерея → «Добавить в строку меню»): id из ui/Controls.h, правый — первый
    std::vector<std::string> controls;
    float controlSymbol = 14;          // символ элемента в строке меню, кегль
    // [M] s8 «Строка меню»: у «Фокусирования», «Повтора экрана», «Дисплея», «Звука», «Исполняется» — «Показывать во время
    // использования» (по умолчанию, как у Mac) или «Всегда»: id → "active" / "always"
    std::map<std::string, std::string> controlModes;
    bool showSpotlight = true;         // лупа Spotlight в строке меню (флажок «Spotlight» в настройках)
    bool showKeyboardLayout = true;    // раскладка окна с фокусом (RU, EN…) рядом со значками программ
    bool showPrivacy = true;           // точка у Пункта управления может работать и без острова
    float privacyRim = 0.8f, privacyInset = 0.3f;
};

struct MenuTheme {
    float itemHeight = 24;
    float fontSize = 13;
    float paddingV = 5;
    float highlightInset = 6;
    float highlightRadius = 7;
    float textInset = 22;
    float textInsetIcons = 38.5f;
    float iconCenter = 24.5f;
    float iconSize = 10.4f;  // символ SF «малого» масштаба при тексте 13 pt
    float imageSize = 16;    // значок-картинка пункта (программа, документ), pt
    float checkCenter = 14.5f; // центр галочки в меню без значков
    float titleIconCenter = 8.5f, titleIconAdvance = 20; // значок в строке перед названием (MenuItem::titleIcon)
    float headerSize = 11;   // заголовок раздела меню («Размер»)
    float rightInset = 18;
    float shortcutGap = 32;
    float separatorHeight = 11;
    float separatorInset = 17;
    float minWidth = 200;
    float cornerRadius = 13;
    float gap = 2;
    float dockGap = 7;       // меню у нижнего края: низ стекла — в стольких pt над плашкой Dock
    float searchHeight = 30;      // строка с полем поиска («Справка»)
    float searchFieldHeight = 22; // само поле
    float searchFieldRadius = 6;
    int searchResults = 12;       // сколько найденных пунктов показывать
    bool macShortcuts = true;
};

enum class IconStyle { Auto, Plate, Original };
// Край экрана, у которого стоит Dock («Расположение Dock на экране» [M]: слева, внизу, справа)
enum class DockEdge { Bottom, Left, Right };
enum class GlassDebug { Off = 0, Mask, Normals, Displacement, Specular };

// Геометрия Dock в пропорциях от видимого размера иконки — так в Tahoe (замер [M])
struct DockTheme {
    float iconSize = 40;           // видимый сквиркл, pt
    float iconFraction = 0.82f;    // доля картинки иконки, занятая сквирклом
    float appleIconFraction = 0.8047f; // то же у значков Apple из выгрузки с Mac (сетка 824/1024)
    bool magnification = true;
    float magnifiedSize = 80;
    float influenceTiles = 3.85f;
    // [M] Mac пользователя (три размера Dock): поля сверху/снизу и сбоку растут с иконкой только до предела —
    // при иконках 40, 51 и 57 поле сверху 16 px, сбоку 14 px; радиус угла плашки — четверть её высоты
    float gapRatio = 0.31f;
    float paddingVRatio = 0.4f;
    float paddingVMax = 16;        // pt
    float paddingHRatio = 0.38f;
    float paddingHMax = 14;        // pt
    float cornerRadiusRatio = 0.7f;    // радиус угла плашки / размер значка [M] (вместе с cornerExponent 2.6)
    float cornerExponent = 2.6f;       // [M] угол плашки — суперэллипс: дуга тянется дальше круга и мягче входит в прямую
    float iconCornerRatio = 0.2227f;   // [A] сетка значков Apple: радиус угла 228/1024 от размера сквиркла
    float bottomMargin = 4;
    float dotSize = 4;
    float dotOffset = 6;
    float separatorWidth = 1;
    // [M] Тёмное оформление: точка и разделитель — свет, прибавленный к стеклу (0 — цвет палитры)
    float dotAddDark = 0.482f, separatorAddDark = 0.263f;
    float separatorHeightFraction = 1.29f;
    float separatorSlot = 0.58f;
    float plateContent = 0.76f;
    float plateRim = 0.18f, plateRimWidth = 0.016f; // светлая кромка подложки: белый, доля стороны сквиркла
    bool showDots = true;
    // «Показывать предложенные и недавние приложения в Dock» [M]: справа от закреплённых, за своим разделителем —
    // незакреплённые запущенные и до recentCount недавно закрытых программ
    bool showRecents = false;
    // Не из macOS: Dock на других мониторах — той же доли экрана по короткой стороне, что на основном (множитель — в этих пределах)
    bool fitMonitor = true;
    float fitMonitorMin = 0.6f, fitMonitorMax = 1.5f;
    // Не из macOS: «Не показывать в Dock» (меню значка → «Параметры»): программы, чьи значки и миниатюры окон в Dock не
    // появляются, хотя они запущены. Ключ — как у Dock (AppIdentity::key: «exe:…» / «aumid:…»), имя — для настроек
    struct HiddenApp {
        std::wstring key, name;
    };
    std::vector<HiddenApp> hiddenApps;
    int recentCount = 3;

    float slot() const { return iconSize * (1 + gapRatio); }               // шаг иконок
    float paddingV() const { return std::min(paddingVRatio * iconSize, paddingVMax); }
    float paddingH() const { return std::min(paddingHRatio * iconSize, paddingHMax); }
    float platterHeight() const { return iconSize + 2 * paddingV(); }
    float platterHeightFor(float size) const { return size + 2 * std::min(paddingVRatio * size, paddingVMax); }
    float magnifiedSlot() const { return magnifiedSize * (1 + gapRatio); }
    float tooltipGap = 10;
    float tooltipFontSize = 13;
    float tooltipPaddingH = 10;
    float tooltipPaddingV = 4;
    float tooltipMaxWidth = 300;   // подпись у Dock слева и справа (она сбоку от значка) — не шире, pt
    DockEdge position = DockEdge::Bottom;
    IconStyle iconStyle = IconStyle::Auto;
    bool reserveSpace = true;
    // Несколько мониторов (theme.dock.monitor): "all" — Dock на каждом; "follow" — один, переезжает к курсору (как Mac);
    // "primary" — один, на основном
    bool allMonitors = true;
    bool followCursor = false;
    // Куда сворачиваются окна: в Dock справа (миниатюра окна, как в macOS по умолчанию) или в значок приложения
    bool minimizeIntoAppIcon = false;
    float thumbnailRadius = 0.06f;   // скругление миниатюры свёрнутого окна, доля её размера
    float thumbnailBadge = 0.5f;     // значок приложения в углу миниатюры, доля иконки
    float thumbnailPlaceholderIcon = 0.5f; // миниатюра без кадра окна: значок посреди карточки, доля её меньшей стороны
    float minIconSize = 24, maxIconSize = 96; // пределы при изменении размера за разделитель
    // Не из macOS: окна программы при наведении на её значок (theme.dock.windowPreviews): true — курсор задержался на значке —
    // над ним панель с картинками всех окон программы, как у панели задач Windows; false — как у Mac, окна только в меню значка
    bool windowPreviews = true;
};

// Модуль Пункта управления в настройках: id элемента (ui/Controls.h), размер ("small" 1×1, "medium" 2×1, "large" 2×2,
// "wide" 4×1; пусто — по умолчанию) и место в сетке (колонка, ряд; −1 — первое свободное место по порядку)
struct ModuleSlot {
    std::string id;
    std::string size;
    int col = -1, row = -1;
};

// Пункт управления и индикатор громкости [M] по apple-press/control-center.jpg и tahoe-2025/ms-volume-brightness.png
struct ControlCenterTheme {
    // Какие модули показывать и где (без места — раскладываются по сетке слева направо, сверху вниз)
    std::vector<ModuleSlot> modules{{"wifi"}, {"nowPlaying"}, {"bluetooth"}, {"appearance"}, {"overview"}, {"project"},
                                    {"calculator"}, {"screenshot"}, {"focus"}, {"display"}, {"sound"}};
    float cell = 64;          // размер ячейки сетки (круглая кнопка)
    float gap = 12;
    int columns = 4;
    float offsetY = 13;       // от строки меню до первого ряда
    float screenMargin = 10;  // панель по центру под значком, но не ближе к краю экрана
    float moduleRadius = 0.5f;  // радиус квадратного модуля (Now Playing) в долях ячейки
    float sliderRadius = 0.36f; // радиус модуля-слайдера в долях ячейки
    float detailRadius = 0.22f; // радиус подробной панели в долях ячейки
    float cornerExponent = 2.0f; // показатель угла модулей и панелей (2 — дуга окружности)
    // Фон за Пунктом управления размыт целиком (между модулями тоже), к краям размытие мягко сходит на нет
    float backdropBlur = 4.5f, backdropMargin = 30, backdropFeather = 36; // pt
    float iconCircle = 34.65f; // круг со значком в широких плитках
    float glyph = 22;         // символ в круглой кнопке
    float tileSymbol = 17.4f; // символ в круге плитки
    float tileTextX = 56.1f;  // начало подписей плитки от её левого края
    float titleBaseline = 29, subtitleBaseline = 45; // базовые линии подписей плитки от её верха
    float titleSize = 12.2f;
    float subtitleSize = 10.8f;
    float sliderTitleX = 15.7f, sliderTitleBaseline = 23;
    float trackY = 42;        // центр полосы слайдера от верха модуля
    float symbolDY = 0.65f;   // символы — чуть ниже геометрического центра, как в Tahoe
    float trackStart = 36, trackEndInset = 37, soundTrackStart = 34;
    float sliderIconX = 22, sliderIconRightX = 24, speakerIconX = 20; // центры значков от левого/правого края
    float sliderIconSmall = 15, sliderIconBig = 13.75f, speakerSmall = 14.3f, speakerBig = 14.3f;
    float npArt = 40, npPad = 14, npTitleBaseline = 84, npControlsY = 111.3f, npSkipDX = 40.95f, npPlay = 21.8f, npSkip = 15;
    float editHeight = 24, editPadH = 12, editGap = 17, editTextSize = 12.1f; // кнопка «Изменить настройки»
    float soundTrackEndInset = 77, soundIconRightX = 60.5f, outputButtonX = 27, outputButtonSize = 26; // «Звук» с кнопкой выхода
    float outputButtonGlyph = 12.75f; // airplayaudio в кнопке выхода, кегль
    struct Detail { // подробная панель (сети Wi-Fi, выход звука …)
        float padX = 14, padTop = 6, padBottom = 8;
        float headerHeight = 40, headerTitleSize = 13, headerBaseline = 25, switchWidth = 32, switchHeight = 18;
        float sectionHeight = 24, sectionTitleSize = 11, sectionBaseline = 17;
        float itemHeight = 32, itemCircle = 24, itemSymbol = 11.5f, itemTextSize = 13, itemTextX = 46, itemBaseline = 20.5f;
        float footerHeight = 28, footerBaseline = 18.5f, separatorHeight = 11, sliderHeight = 34;
        float highlightInset = 6, highlightRadius = 8;
        // Ползунок панелей «Дисплей» и «Звук»: полоса от sliderTrackStart до правого края − sliderTrackEndInset (от
        // внутренних полей padX), значки на концах — в sliderIconX и sliderIconRightX от них
        float sliderTrackStart = 18, sliderTrackEndInset = 22, sliderIconX = 5, sliderIconRightX = 7;
        int maxItems = 8;
        // «Громкость программ» в панели «Звук»: строка в одну линию — значок (центр в appIconX от поля), имя с appNameX
        // на уровне значка, ползунок справа до края − appTrackEndInset. Колонка имён — по самому длинному (от appNameMin до
        // appNameMax, длиннее — многоточие), ползунки всех программ начинаются ровно друг под другом
        float appHeight = 34, appIcon = 20, appIconX = 10, appNameX = 28, appTitleSize = 12, appTitleBaseline = 21.5f;
        float appNameMin = 56, appNameMax = 104, appNameGap = 12, appTrackEndInset = 22;
        int maxApps = 6;
        // Показание «Системы»: название слева и значение справа на meterBaseline, под ними полоса (meterBarY, толщина
        // meterBar) — сколько из максимума (загрузка — из 100 %, температура — из stats.tempMax)
        float meterHeight = 40, meterBaseline = 17, meterBarY = 29, meterBar = 4;
    } detail;
    struct Stats { // «Система» (не из macOS): кольца загрузки, температура, опрос датчиков
        bool useArgus = false;                  // только по выбору пользователя, локальный MCP Argus
        float interval = 2;                       // с между замерами, пока показания видны
        float ringMedium = 34, ringLarge = 56;    // диаметр кольца на плитке 2×1 и квадрате 2×2
        float mediumRingY = 25, mediumLabelBaseline = 56; // 2×1: центр кольца и подпись под ним (от верха плитки)
        float ringWidth = 4, ringWidthLarge = 6;  // толщина кольца
        float ringLabelSize = 10, ringValueSize = 15; // проценты в кольце 2×1 и в кольце 2×2
        float tempMax = 100;                      // °C — полная полоса температуры в подробной панели
        float hotTemp = 85;                       // °C — с неё температура рисуется оранжевым
        // Элемент строки меню: столбики «ЦП» над «5 % 41°» — кегли, базовые линии от верха строки, зазор между столбиками,
        // прозрачность подписи
        float menuLabelSize = 8, menuValueSize = 11, menuLabelBaseline = 12.5f, menuValueBaseline = 23.5f, menuGap = 9;
        float menuLabelOpacity = 0.7f;
    } stats;
    struct { // «Трекпад» (не из macOS): заряд трекпада Apple — от помощника администратора
        float interval = 60; // с между вопросами драйверу, пока плитка видна (заряд меняется медленно)
    } trackpadBattery;
    float trackHeight = 4;    // полоса слайдера
    float hudWidth = 292, hudHeight = 64, hudTrack = 3.5f, hudRadius = 19.25f, hudTitleSize = 12.2f;
    float hudTitleX = 17.15f, hudTitleBaseline = 23.1f, hudTrackY = 42, hudTrackStart = 32.35f, hudTrackEndInset = 38.5f;
    float hudIconX = 20, hudIconRightX = 24.2f, hudIcon = 14.3f, hudDotsDY = 5.3f;
    float hudHold = 1.5f;     // сколько индикатор висит после изменения, с
    // Под курсором модуль ровно светлеет (свет «экраном», 0..1), при нажатии — сильнее. Стрелка «›» у модулей
    // с подробной панелью и ручка ползунка — только под курсором
    float hoverGlow = 0.05f, pressGlow = 0.10f;
    float chevronSize = 12, chevronRightX = 19;         // chevron.right: кегль и центр от правого края модуля
    float knobWidth = 18, knobHeight = 14;              // ручка ползунка
    // [M] rec8 (1:1, четыре кадра): пока ползунок зажат, белая таблетка становится стеклом 23 × 18 с углом 7 того же
    // центра; под ним тень, сдвинутая вниз на knobGlowDy; белая заливка полосы под стеклом чуть приглушена (250 → 238).
    // Цвета стекла — общие для всех ползунков (colors.*.knobGlass*). Плитка при этом не меняется
    float knobPressWidth = 23, knobPressHeight = 18, knobPressRadius = 7, knobGlowDy = 2;
    float knobPressDim = 0.08f;
    // Размеры элементов [M] галерея Mac пользователя (rec13): средняя кнопка 2×1 — значок без круга с центром в 31 pt
    // от левого края, название полужирным 13.5 pt с 55 pt (до трёх строк, по центру по высоте); большая 2×2 — значок
    // в (31, 32.5), название снизу слева с 13 pt, нижняя базовая линия в 121 pt; компактный ползунок 2×1 — название
    // в (17, 26), полоса от 44 pt до правого края − 17 на высоте 42, динамик в 26 pt, кнопка выхода звука вверху справа
    float mediumIconX = 31, mediumSymbol = 20, mediumTitleX = 55, mediumTitleSize = 12, mediumTitleLine = 15;
    float mediumTitleRight = 15; // [M] rec16: справа от названия кнопки 2×1 — столько pt (длинное слово переносится)
    float largeSymbolX = 31, largeSymbolY = 32.5f, largeSymbol = 22, largeTitleX = 13, largeTitleBaseline = 121, largeTitleLine = 14;
    float compactTitleX = 17, compactTitleBaseline = 26, compactTrackStart = 44, compactTrackEndInset = 17, compactIconX = 26;
    float compactButtonX = 26, compactButtonY = 21;
    float batterySymbol = 22, batteryTextSize = 13; // «Аккумулятор» 2×1: символ батареи и «100 %» по центру
    // Режим правки [M] Mac пользователя (rec13/rec14): у модулей — кружок «−» 20 pt с центром в 7 pt от левого верхнего
    // угла; под модулями — пустые ячейки-круги, сетка не ниже editRows рядов и всегда с одним свободным рядом снизу;
    // весь экран, кроме Пункта управления и галереи, затемнён на editDim; поднятый модуль увеличен в liftScale раз
    float badgeSize = 20, badgeOffset = 7, badgeMinusWidth = 9, badgeMinusHeight = 2;
    Color badgeFill{0, 0, 0, 0}, badgeGlyph{0.12f, 0.12f, 0.14f, 1}; // кружок — стекло editBadge, заливка поверх — прозрачная
    int editRows = 8;
    // [M] rec16: место, куда ляжет модуль, — «лунка»: стекло пустой ячейки вполовину, формой модуля
    float editDim = 0.11f, liftScale = 1.06f, dropOpacity = 0.5f;
    // [M] Пустая ячейка — стекло editSlot (над синими обоями лавандовое: 103/107/213 при обоях 47/75/166)
    float slotOpacity = 1.0f;
};

// Галерея «Изменить элементы управления» [M] Mac пользователя (rec13, rec14: 1080p, 1 px = 1 pt): окно 736 × 900 без
// заголовка, по центру по горизонтали и чуть выше середины. Слева — поиск и разделы (строка 46, значок 26), справа —
// разделы с элементами настоящего размера Пункта управления (ячейка 64, промежуток 12, 6 колонок) и подписями 11 pt,
// снизу — подсказка и «Готово». Все размеры — pt от левого верхнего угла окна
struct GalleryTheme {
    float width = 736, height = 900, radius = 26, topFraction = 0.25f, screenMargin = 16;
    float sidebarWidth = 246;                   // линия-разделитель — по этой границе
    float searchX = 21, searchY = 21.5f, searchWidth = 203, searchHeight = 26, searchIconX = 14.5f, searchTextX = 28.5f;
    float focusRing = 3.5f;
    float itemX = 20.5f, itemTop = 58.5f, itemWidth = 205, itemHeight = 46, itemRadius = 10;
    float itemIcon = 26, itemIconX = 23, itemTextX = 47, itemTextSize = 13;
    float scrollbarWidth = 10, sidebarScrollbarX = 231.5f, sidebarScrollbarTop = 61.5f;
    float contentScrollbarRight = 1.5f, contentScrollbarTop = 23.5f;
    float headerX = 262.5f, gridX = 269.5f, headerSize = 13, firstBaseline = 26.5f, headerToTiles = 23.5f;
    int columns = 6;
    float captionSize = 11, captionLine = 14, captionBaseline = 16.5f, captionToDivider = 28, dividerToHeader = 25;
    float dividerRight = 18.5f;
    float barTop = 827.5f, hintX = 264.5f, hintSize = 13, hintBaseline = 34, hintLine = 16;
    float doneWidth = 70, doneHeight = 28, doneRight = 20, doneBottom = 22, doneTextSize = 13;
    float badgeSize = 20, badgeOffset = 5.5f;   // «+» у элемента под курсором: центр от его левого верхнего угла
    Color doneColor{0.063f, 0.431f, 0.973f, 1}, addBadge{0.204f, 0.78f, 0.349f, 1};
    Color selection{0, 0, 0, 0.16f}, separator{0, 0, 0, 0.13f}, scrollKnob{0.455f, 0.455f, 0.455f, 1};
    Color scrollTrack{1, 1, 1, 0.55f};
    // [M] Текст на светлом стекле окна — фон, затемнённый на ~130/255 (plus-darker): чёрный ≈ 0.75 поверх фона.
    // В тёмном оформлении — подписи палитры
    Color label{0, 0, 0, 0.75f};
};

// Окна меню рабочего стола [M] rec17 (Mac пользователя, тёмное оформление, 1 px = 1 pt): «Свойства» (Get Info),
// «Параметры вида» и «Быстрый просмотр». Окно: заголовок 28, светофор Ø13.5 через 23 (центр первого — в 14.5 от
// левого края), заголовок 13 pt; у панели — только «закрыть» и мелкий серый заголовок
struct DesktopWindowsTheme {
    float titleHeight = 28, traffic = 14, trafficPitch = 23, trafficX = 16.5f, titleSize = 13, radius = 19.5f;
    // [M] «Об этом Mac»: кнопки 14, центры в 16.5 / 39.5 / 62.5 от края и в 15.5 от верха; серые (недоступная, окно не в
    // фокусе) — полупрозрачные: белый 0.17 в тёмном (обои окрашивают их, как фон), чёрный 0.1 в светлом
    float trafficY = 15.5f, trafficGrayDark = 0.21f, trafficGrayLight = 0.1f;
    float panelTitleHeight = 22, panelTitleSize = 11;
    // «Свойства»: ширина 276; шапка — значок 32, имя и размер 13 полужирным, «Изменен:» 11; разделы с треугольником,
    // подписи справа до колонки 108, текст 12 через 17, превью до 150
    float infoWidth = 276, infoPad = 14, infoIcon = 32, infoHeader = 50, infoSectionHeight = 26, infoSectionSize = 13;
    float infoLabelColumn = 108, infoTextSize = 12, infoLine = 17, infoPreview = 150, infoTableRow = 19;
    // «Параметры вида»: ширина 377, отступ 20, строки с выбором 28, ползунки 50, флажки 21
    float viewWidth = 377, viewPad = 20, viewTextSize = 13, viewPopupRow = 28, viewSliderRow = 50, viewCheckRow = 21;
    float viewPopupX = 150;
    // Ползунок с делениями [M] rec17: дорожка от 43 pt слева до 59 pt справа, ручка — вертикальная «таблетка» 10×18,
    // 9 делений через 5.5 pt под дорожкой; значки документа 14 (центр в 26 pt от левого края) и 28 (35 pt от правого)
    float viewSliderLeft = 43, viewSliderRight = 59, viewKnobWidth = 10, viewKnobHeight = 18, viewTicks = 9, viewTickOffset = 5.5f;
    // [≈] зажатая ручка — стекло, как у всех ползунков (ui/Slider.h): больше «таблетки» на 5 и 4, угол 7
    float viewKnobPressWidth = 15, viewKnobPressHeight = 22, viewKnobPressRadius = 7, viewKnobGlowDy = 2;
    float viewSmallDoc = 14, viewSmallDocX = 26, viewBigDoc = 28, viewBigDocRight = 35;
    // «Быстрый просмотр»: картинка до 512 pt, окно не больше 0.7 рабочей области
    float quickLook = 512, quickLookScreen = 0.7f;
    // «Об этом компьютере» [M] «Запись экрана — 2026-10-25 в 23.53.43.mov» (Mac пользователя, 1 pt = 1 px): окно 327 ×
    // 516 (высота — по содержимому), верх — в aboutTop доли свободного места экрана; картинка устройства 150 с верха 94;
    // модель 22 жирным (базовая линия 252.5), под ней 10 (270.5); строки 11: подписи по правому краю до 125, значения
    // с 135, первая базовая линия 305.5, перенос через 14, следующая строка — через 16; кнопка «Подробнее…» 24 высотой
    // через 24.5 под последней строкой, текст 13, поля 13; копирайт 11 через 14, первая строка — в 49.5 под верхом
    // кнопки, низ окна — 32 под последней
    float aboutWidth = 327, aboutTop = 0.25f, aboutImageTop = 94, aboutImageWidth = 150;
    float aboutTitleSize = 22, aboutTitleBaseline = 252.5f, aboutSubtitleSize = 10, aboutSubtitleBaseline = 270.5f;
    // Длинная модель (у Mac не бывает — «MacBook Pro»): поля по бокам aboutTitleInset; шрифт мельче, но не меньше
    // aboutTitleMinScale от своего, дальше — «…»
    float aboutTitleInset = 18, aboutTitleMinScale = 0.7f;
    float aboutTextSize = 11, aboutLabelRight = 125, aboutValueX = 135, aboutValueRight = 24, aboutFirstBaseline = 305.5f, aboutLine = 14, aboutRowGap = 2;
    float aboutButtonGap = 24.5f, aboutButtonHeight = 24, aboutButtonTextSize = 13, aboutButtonPadH = 13, aboutButtonRadius = 7;
    float aboutCopyrightSize = 11, aboutCopyrightTop = 49.5f, aboutCopyrightLine = 14, aboutBottom = 32;
    // Кромка окна [M] «Об этом Mac»: внутри светлая линия 1 px — по верху ярче (тёмное: белый 0.42 по верху, 0.3 по бокам),
    // снаружи тёмная 1 px (чёрный 0.85); светлое оформление — белая 0.35 по верху, чёрная 0.22 по бокам, снаружи 0.12
    // В тёмном светлая кромка прибавляется к фону (plus-lighter, как у Mac — цвет фона в ней сохраняется): rim*Dark — сколько
    float rimTopDark = 0.35f, rimSideDark = 0.32f, outlineDark = 0.9f, rimTopLight = 0.35f, rimSideLight = 0.22f, outlineLight = 0.12f;
    // [M] Фон «Об этом Mac» — обои под окном, размытые гауссом aboutBlur (σ, pt) далеко за его края, в CIELAB:
    // L' = lab[0]·L + lab[1], a' = lab[2]·a + lab[3], b' = lab[2]·b + lab[4] (среднее — в линейном свете)
    float aboutBlur = 128;
    float aboutRefresh = 0.25f; // с: живые обои — фон окна пересчитывается по новым кадрам не чаще
    // [M] Тень окна «Об этом Mac» — гауссова: {плотность, σ, сдвиг вниз, насколько контур шире окна (< 0 — уже)}, pt;
    // в светлом оформлении плотность × shadowLight
    float shadow[4] = {0.92f, 23, 16, -7};
    float shadowLight = 0.6f;
    float aboutLabDark[5] = {0.109f, 9.98f, 0.306f, 1.27f, 2.52f}, aboutLabLight[5] = {0.1032f, 87.61f, 0.0956f, 0.30f, -0.40f};
};

// Переключатель программ (Alt+Tab ≈ Cmd+Tab) [M] rec23-cmd-tab.mov (Mac пользователя, 1 pt = 1 px): панель по центру
// экрана, ячейки 120 через 14, поля 28; выбранная — светлый сквиркл ячейки с углом 34, угол панели — 28 + 34
// (концентрично), оба — суперэллипс с показателем 2.2; значок — холст Apple 128 (сквиркл 103)
struct AppSwitcherTheme {
    bool enabled = true;             // Alt+Tab — наш переключатель (выкл. — переключатель Windows)
    float cell = 120, cellRadius = 34, gap = 14, padding = 28, cornerExponent = 2.2f;
    float icon = 128;                // холст значка Apple; видимый сквиркл — dock.appleIconFraction от него
    float labelSize = 13, labelBaseline = 16;
    float highlight = 0.26f;         // выбранная ячейка «осветляет» стекло сложением
    float screenMargin = 40, minCell = 48; // [≈] много программ — панель не шире экрана без полей, ячейки меньше
};

// «Показать все окна» (App Exposé) [M] A5 — theme.json → appExpose
struct AppExposeTheme {
    float marginTop = 20, marginX = 40, rowGap = 32, columnGap = 40, labelGap = 12, labelSize = 13, bottomGap = 24;
    float maxScale = 0.94f;
    float stripHeight = 190, stripThumbWidth = 120, stripThumbHeight = 90, stripPitch = 214, stripThumbCenter = 85, stripLabelGap = 32;
    float borderWidth = 4.5f, borderOffset = 1, windowRadius = 8, shadowSize = 18, shadowOpacity = 0.28f;
};

// Spotlight [M] — запись экрана Mac пользователя (Tahoe 26, 1 pt = 1 px) и WWDC25
struct SpotlightTheme {
    float width = 640, barHeight = 56;
    float top = 0.2333f;            // верх капсулы — доля высоты экрана
    float radius = 28;              // радиус раскрытой панели (капсула — по высоте)
    float iconX = 30, iconSize = 22;
    float textX = 59, fontSize = 26;
    float fontTracking = 0.4f;      // [M] трекинг поля, pt (снимок Mac: «Поиск Spotlight» 179 px)
    float caretHeight = 30, caretDx = 1, caretDy = -0.7f; // [M] курсор ввода поля: высота, сдвиг в пустом поле, сдвиг середины
    // Кнопки «каплей» [M]: перемычки — сглаженный минимум шириной liquidSmooth pt; круги выходят из-под края строки —
    // первый из точки на liquidOffset pt левее своего места, остальные сжатой цепочкой (шаг × liquidCompress), радиус
    // растёт от liquidStart своего
    float liquidSmooth = 30, liquidStart = 0.3f, liquidOffset = 57, liquidCompress = 0.5f;
    float liquidSmoothBack = 44; // уходя в строку (или в панель), круги сливаются шире — цепочка до конца одна капля
    float liquidDepth = 60, liquidRamp = 40; // круг глубже под краем строки — не сливается с ней (край не вспухает)
    float glyphBlur = 4;            // значок кнопки проступает из расфокуса такой силы, pt
    float appsWidth = 844, appsHeight = 577; // [M] панель «Приложений» шире строки (у остальных режимов — width × browseHeight)
    int appsColumns = 7;
    float scroller = 16;            // [M] полоса прокрутки справа в панелях режимов (место под неё), pt
    float scrollerKnob = 11, scrollerInset = 3, scrollerMinKnob = 28, scrollerAlpha = 0.36f; // её ползунок
    // [M] В тёмном оформлении текст, символы и линии «светятся» — к стеклу прибавляется серый (plus-lighter): основной текст,
    // вторичный (подсказка, значки), третичный, линии, текст плашек; 0 — обычным наложением
    float vibrantLabel = 0.83f, vibrantSecondary = 0.482f, vibrantTertiary = 0.3f, vibrantSeparator = 0.157f, vibrantChip = 0.54f;
    // и плашки — тоже прибавкой серого: плашка-фильтр, метка категории, клавиши-плашки, плашка автодополнения
    float vibrantChipFill = 0.035f, vibrantToken = 0.12f, vibrantKeycap = 0.06f, vibrantCompletion = 0.1f;
    float rowHeight = 57, rowIcon = 32, rowIconX = 36, rowTextX = 71.5f;
    float titleSize = 15, subtitleSize = 14, detailSize = 12;
    float titleY = 18, subtitleY = 40.5f;   // середина заглавных названия и подписи от верха строки результатов
    float listPad = 8, separatorInset = 20;
    float selectionInset = 10, selectionInsetRight = 12, selectionRadius = 12, selectionAlpha = 0.09f;
    float vibrantSelection = 0.18f;         // выделенная строка в тёмном — серый прибавляется к стеклу
    float resultsGap = 11;                  // от плашек-источников до первой строки результатов
    float resultsMaxHeight = 466;           // панель результатов не выше — дальше список прокручивается
    // Автодополнение в поле: остаток названия лучшего результата на светлой плашке, за ним «— Открыть» (completionHint
    // pt), справа — значок результата topIcon в topIconRight от края
    float completionHeight = 30, completionRadius = 7, completionAlpha = 0.12f, completionPad = 4, completionHint = 17;
    float topIcon = 26, topIconRight = 33;
    int maxRows = 30;
    bool commands=true, activityHistory=true, resultTools=true, smartFiles=true;
    // Режимы Tahoe (⌘1…⌘4): кнопки справа от строки и панель режима (theme.json → spotlight)
    float buttonSize = 54, buttonGap = 10, buttonIcon = 20;
    float keycapSize = 11, keycapBox = 16.5f, keycapGap = 5.5f, keycapRight = 18.5f, keycapRadius = 4, keycapAlpha = 0.06f;
    float browseHeight = 546, browseInset = 20, modeIconSize = 23, modeIconX = 31.5f;
    float menuButton = 21, menuButtonRight = 33, contentTop = 4, appsContentTop = 0;
    float chipHeight = 24, chipTop = 11, chipBelow = 10, chipSize = 15, chipPadH = 8.5f, chipGap = 8.5f, chipRadius = 7.5f, chipMinWidth = 0;
    float chipEdge = 8;             // строка плашек может выйти за поле справа — до стольких pt от края панели
    // Метка выбранной категории в поле «Приложений» [M]: плашка tokenHeight, угол tokenRadius, поля tokenPadH, белый tokenAlpha;
    // левый край — в tokenX от начала текста поля, курсор — в tokenGap за ней
    float tokenHeight = 31, tokenRadius = 8, tokenPadH = 6, tokenGap = 8, tokenAlpha = 0.155f, tokenX = 1;
    float chipAlpha = 0.28f, chipAlphaDark = 0.1f;
    float sectionSize = 13, sectionHeight = 34;
    int gridColumns = 5;
    float gridInset = 20;
    float appIcon = 61, appRow = 102, appIconY = 49.5f, appLabelY = 96, appLabelSize = 13, appSepAbove = 15, appSepBelow = 0;
    int appLabelWeight = 500;       // подпись значка в сетке «Приложений» — начертание (500 — Medium)
    float appSepInset = 0;
    float thumbSize = 70, fileRow = 128, thumbY = 35, fileLabelY = 88, fileLabelLine = 18, fileLabelSize = 13;
    float thumbRadius = 3.5f, thumbShadow = 0.16f;
    float badgeSize = 16, badgeInset = 3; // значок программы документа на углу превью «Файлов»
    float fileSepAbove = 0, fileSepBelow = 4;
    float listRow = 56, listIcon = 30, listIconX = 35.5f, listTextX = 71, listTitleSize = 17, listSubtitleSize = 14.5f;
    float listTitleY = -9.5f, listSubtitleY = 11, listHeader = 35, listHeaderY = 21.5f;
    float copyButton = 26, copyButtonRight = 31, copyIcon = 13, copyAlpha = 0.11f;
    float quickKeysHeight = 17, quickKeysSize = 12, quickKeysPadH = 6.5f, quickKeysRadius = 4.5f, quickKeysAlpha = 0.07f;
    int quickKeysMax = 12;
    bool appsList = false, filesList = false; // вид «Программ» и «Файлов»: список вместо значков (меню «···»)
    // Быстрые клавиши действий (user.json → theme.spotlight.quickKeys: {"<цель действия>": "<клавиши>"})
    std::vector<std::pair<std::wstring, std::wstring>> quickKeys;
};

// Цвета содержимого на стекле, которое подстраивается под фон (Пункт управления, индикатор громкости,
// подробные панели): светлое содержимое над тёмным стеклом и тёмное — над светлым. Одни на все такие окна
struct VibrantColors {
    Color label{1, 1, 1, 1}, tileSubtitle{1, 1, 1, 0.9f}, secondary{1, 1, 1, 0.6f}, tertiary{1, 1, 1, 0.45f};
    Color fill{1, 1, 1, 0.18f}, separator{1, 1, 1, 0.16f}, track{0, 0, 0, 0.10f}, trackFill{1, 1, 1, 1};
    Color hover{1, 1, 1, 0.10f}, press{1, 1, 1, 0.16f};
    Color trackDark{1, 1, 1, 0.11f};  // дорожка в тёмном оформлении — светлее стекла (в светлом — темнее)
    Color ticks{1, 1, 1, 0.25f};      // деления под дорожкой индикатора громкости
    // Текст «светится» поверх стекла (plus-lighter): к цвету стекла прибавляется серый (label, подписи, стрелка «›»)
    bool plusLighter = false;
    Color glyph{1, 1, 1, 1};          // символы на модулях (круглые кнопки, значки ползунков) — обычным цветом
    Color chevron{0.35f, 0.35f, 0.35f, 1}; // «›» под курсором — тусклее заголовка (светится поверх стекла)
    Color knob{1, 1, 1, 0.87f};       // ручка ползунка под курсором
    Color button{1, 1, 1, 0.2f};      // круглая кнопка на модуле (выход звука)
    Color glyphSecondary{1, 1, 1, 0.33f}; // вторичный слой символа (уголки camera.viewfinder)
    Color placeholder{1, 1, 1, 0.07f};    // заглушка обложки, когда ничего не играет
};

// Общие правила стеклянных панелей (Spotlight, «Загрузки», окно трея, подробности Пункта управления):
// отступы, заголовок раздела, подсветка строк и ячеек, кнопка-капсула
struct PanelTheme {
    float padding = 12;
    float titleSize = 13;          // заголовок панели — полужирный
    float sectionSize = 11;        // заголовок раздела — полужирный, второстепенный цвет (как в боковых панелях macOS)
    float sectionHeight = 24;
    float itemInset = 6;           // подсветка отступает от края панели; радиус — концентрично панели
    float hoverAlpha = 0.10f, pressAlpha = 0.18f;
    float cellRadius = 10;         // подсветка ячейки сетки (окно трея, «Загрузки»)
    float buttonHeight = 22, buttonSize = 12, buttonPadH = 12, buttonFillAlpha = 0.10f;
};

// Стопка папки в Dock, вид «Сетка» («Загрузки»)
struct StackTheme {
    int columns = 4, maxRows = 4, maxItems = 60;
    float cell = 86, icon = 54, radius = 18, headerHeight = 36, labelSize = 11, gap = 10;
};

// Окна программы над значком Dock при наведении (theme.windowPreview): как переключатель программ, только с окнами, pt
struct WindowPreviewTheme {
    float pictureHeight = 112;                 // картинки окон в строке (Dock внизу) — одной высоты, ширина по пропорциям
    float pictureWidth = 176;                  // в столбце (Dock сбоку) — одной ширины
    float minAspect = 0.75f, maxAspect = 1.9f; // слишком узкое или широкое окно — в этих пропорциях (картинка обрезается)
    float padding = 10, cellPadding = 10, gap = 2;
    float pictureRadius = 8, cornerExponent = 2.6f;
    float labelGap = 7, labelSize = 12, labelHeight = 15;
    float highlight = 0.12f;                   // ячейка под курсором осветляет стекло (сложение), как в переключателе
    float labelDim = 0.7f;                     // подписи остальных окон — тусклее
    float shadowSize = 9, shadowOpacity = 0.32f, outline = 0.14f;
    float closeSize = 20, closeSymbol = 9;
    float minimizedOpacity = 0.62f;
    float gapToDock = 8, screenMargin = 8, minScale = 0.4f;
    // Курсор идёт к панели наискосок (над соседними значками, через зазор): треугольник от точки ухода со значка к ближнему
    // краю панели, шире её на aimSlack с каждой стороны; к краю должен приблизиться хотя бы на aimStep
    float aimSlack = 16, aimStep = 2;
    int maxCards = 10, refreshMs = 33;
};

// Окно настроек — как «Системные настройки» Tahoe. [M] reference/tahoe-2025/ms-menubar-settings.png
// (1.18 px/pt: кегль 13 pt и боковая панель 214 pt). Все размеры — pt
struct SettingsTheme {
    float width = 700, height = 560, radius = 26, zoomMargin = 12;
    float inset = 8.5f, sidebarWidth = 214, sidebarRadius = 17.5f;
    float traffic = 14, trafficPitch = 22, trafficInset = 17;
    float searchTop = 51.5f, searchHeight = 26, searchInset = 9.5f, searchIconX = 14.5f, searchTextX = 28;
    float itemGap = 12, itemHeight = 31.5f, itemInset = 9.5f, itemRadius = 8, itemIcon = 20, itemIconX = 15, itemTextGap = 6.5f;
    float itemGroupGap = 12.5f;
    float navWidth = 69, navHeight = 35, navGap = 8.5f, titleGap = 14, titleSize = 15;
    float contentInset = 20, contentTop = 50;
    float rowHeight = 36, iconRowHeight = 41, rowInset = 10, groupRadius = 10.5f, groupGap = 9.5f;
    float sectionGap = 54, sectionBaseline = 12.5f;
    float textSize = 11, textPadV = 9;
    float switchWidth = 34, switchHeight = 15, switchKnob = 21;
    float checkSize = 14.5f, checkRadius = 3.5f, checkX = 13.5f, rowIcon = 19, rowIconX = 36.5f, rowTextX = 61;
    float buttonHeight = 22.5f, buttonRadius = 6.5f, buttonPadH = 12;
    float popupCircle = 17, popupGap = 12;
    float segmentHeight = 22, segmentPadH = 12;
    float sliderWidth = 200, sliderTrack = 4, sliderKnobW = 20, sliderKnobH = 13;
    // [M] снимки Mac c-00.22.47…25.42 (без сжатия, светлое и тёмное одинаково): середина и кромка 1 px по краю — насыщеннее
    Color trafficRed{1.0f, 0.251f, 0.275f, 1}, trafficYellow{0.961f, 0.859f, 0.0f, 1}, trafficGreen{0.0f, 0.871f, 0.357f, 1};
    Color trafficRedRim{1.0f, 0.0f, 0.024f, 1}, trafficYellowRim{0.949f, 0.808f, 0.0f, 1}, trafficGreenRim{0.0f, 0.824f, 0.133f, 1};
};

// Окно трея под кнопкой-шевроном в строке меню (значки, которые не закреплены в строке)
// Полоса скрытых значков строки меню (шаг и размер значков — из MenuBarTheme)
struct TrayPopupTheme {
    enum class Icons { MenuBar, Monochrome, Color } icons = Icons::MenuBar; // вид значков: как в строке меню или свой
    float padding = 4;           // поле вокруг ряда значков
    int maxColumns = 6;          // значков в ряду, дальше — следующий ряд вниз (настройка «Значков в ряду»)
    float radius = 18.5f;
    float offsetY = 6;           // зазор между строкой меню и полосой
    float screenMargin = 8;      // у края экрана полоса сдвигается внутрь
    float emptyFont = 12, emptyPadding = 14;
    float tooltipGap = 6, tooltipFont = 12, tooltipPaddingH = 9, tooltipPaddingV = 3, tooltipMaxWidth = 300;
    float chevronSymbol = 11;    // chevron.down в строке меню, кегль
};

struct TooltipGlass {
    float blur = 12;
    float tintBoost = 0.35f;
    float bezel = 8;
    float refraction = 8;
};

// Ползунок — общий для всей оболочки (ui/Slider.h)
struct SliderTheme {
    float grabSlop = 2; // нажатие ближе стольких pt к ручке берёт ручку (она не прыгает к курсору), дальше — ставит под курсор
};

// «Остров» (ui/Island; числа и откуда они — config/theme.json → island, docs/motion-spec.md → «Остров»)
struct IslandTheme {
    // Поведение — «Системные настройки» → «Остров» (user.json → theme.island)
    bool enabled = true;
    std::string idle = "always";         // в простое: always — вырез на месте, hover — выплывает при наведении, events — только для событий
    std::string openOn = "hover";        // раскрытие: hover — курсором, click — нажатием
    std::string monitor = "primary";     // primary — на основном мониторе, cursor — на мониторе с курсором
    std::string size = "medium";         // small | medium | large
    bool shelfShake=true,shelfNotes=true;
    std::string shelfLifetime="never";
    std::string shelfMode = "copy";      // что делать с файлами, которые забирают с полки: copy | move
    std::wstring hotkey = L"Ctrl+Alt+Shift+I"; // раскрыть или свернуть с клавиатуры ("" — нет)
    bool media = true, notifications = true, notifyPreview = true, shelf = true, shelfPersist = true, timer = true, hudVolume = true,
         hudKeyboard = true, downloads = true, screenshots = true, charging = true, privacy = true, split = true, sounds = true,
         peekOnTrackChange = true;
    // Ответ из острова (в тосте есть поле «Ответить», у программы активатор — Telegram Desktop): первое нажатие на баннер —
    // поле ответа, второе — открыть чат; выключено — нажатие сразу открывает программу
    bool notifyReply = true;
    bool showThird=true, downloadHistory=true, downloadSpeed=true, steamDownloads=false;
    bool audioEvents=true, networkEvents=true, usbEvents=false, bluetoothEvents=false, gamepadEvents=false;
    std::string priority="auto";
    int64_t focusUntil = 0; // 0 — выключен, -1 — до отмены, иначе UTC в секундах (core/Focus.h)
    // Замена системного: баннеры уведомлений Windows выключаются у программ (ShowBanner = 0, с откатом), клавиши громкости
    // и музыки обрабатывает оболочка — индикатор громкости и медиа-панель Windows не появляются
    bool replaceBanners = true, replaceVolumeOsd = true;
    // «Снимок экрана» (ui/CaptureOverlay): Win+Shift+S, Print Screen и Win+Shift+3/4/5 — снимок в острове вместо «Ножниц»; куда
    // сохранять (screenshots | desktop | documents | clipboard — только в буфер)
    bool captureKeys = true, captureCursor = false;
    std::string captureSaveTo = "screenshots";
    // Перенесённое из Kadr (docs/architecture.md → «Снимок экрана в острове»): лупа с цветом точки у курсора, скрывать личное
    // на снимке сразу — Win+Shift+4, весь экран, окно (off | basic | strict | all; «вживую» — кнопкой «Цензура»); запись
    // экрана — формат (mp4 | gif), звук компьютера, микрофон
    bool captureLoupe = false, recordAudio = true, recordMic = false;
    std::string capturePrivacy = "off", recordFormat = "mp4";
    float volumeStep = 0.0625f;      // [A] macOS: 16 шагов громкости
    float volumeFineStep = 0.015625f; // [A] macOS: ⌥⇧ — четверть шага (64 шага)
    std::vector<std::wstring> notifyBlocked; // AUMID программ, чьи уведомления остров не показывает
    Color orange{1.0f, 0.624f, 0.039f, 1}, green{0.188f, 0.82f, 0.345f, 1}, red{1.0f, 0.271f, 0.227f, 1}, blue{0.039f, 0.518f, 1.0f, 1}; // [A] системные цвета (тёмное)
    Color timerOrange{0.996f, 0.529f, 0.157f, 1}; // [M iOS 27, IMG_3027] оранжевый таймера (цифры, деления, кнопки) — краснее системного
    float compactHeight = 24;
    float activeHeight = 30;  // капсула с делом (музыка, таймер, загрузка, подсказки) — выше пустой
    float capsuleGap = 4; // «Остров 2.0»: зазор от верха экрана до формы (0 — прежний вырез у края с «плечами»)
    float idleWidth = 96;
    float compactWidth = 172;
    float privacyWidth = 120;
    float hudWidth = 220;
    float layoutWidth = 240;
    float hudGap = 12; // подсказка: между значком и полоской или текстом
    // Три размера острова, как у Dynamic Island: капсула (activeHeight, ширина по содержимому), баннер (cardWidth ×
    // bannerHeight — уведомление, новая песня, снимок, загрузка, полка, приём файлов, запись) и раскрытая карточка (cardWidth,
    // высота по странице). Ширина у баннеров и карточек одна — баннер раскрывается в карточку только вниз
    float cardWidth = 330;
    float bannerHeight = 72;
    // Уведомление под курсором раскрывается: текст целиком, не больше noticeLines строк; с полем ответа (replyHeight, над
    // ним replyGap, угол replyRadius) — ниже на него
    float noticeLines = 5, replyHeight = 32, replyGap = 10, replyRadius = 16;
    // Картинка сообщения [A iOS]: в баннере — миниатюра справа (noticeThumb, угол noticeThumbRadius), в раскрытом — под текстом
    // во всю его ширину, не выше noticePictureMaxHeight (угол noticePictureRadius, сверху noticePictureGap); из файла —
    // не больше noticePictureMax px по стороне (память)
    float noticeThumb = 40, noticeThumbRadius = 8, noticePictureMaxHeight = 170, noticePictureRadius = 12, noticePictureGap = 8, noticePictureMax = 360;
    // Раскрытое уведомление: шапка (значок, заголовок, программа), под ней noticeOpenGap — текст во всю ширину карточки;
    // угол radiusNoticeOpen — концентричен аватарке (поле 16 + её радиус 20), как у баннера: при раскрытии углы те же
    float noticeOpenGap = 10, radiusNoticeOpen = 36;
    float chargeWidth = 330;  // «Зарядка»: капсула по содержимому, не шире
    float chargeHeight = 30;
    float chargeBattery = 24; // и батарейка в ней
    float mediaHeight = 162;
    float shelfHeight = 164;
    float notesRow = 52;
    float notesRows = 3;
    float timerHeight = 72;
    float pickerHeight = 145;
    float overflow = 48;
    float hiddenScale = 0.7f;
    float shoulder = 8;
    float radiusCompact = 11;
    float radiusBanner = 48;   // [M iOS 27] один угол на все раскрытые виды; ниже двойного — капсула
    float radiusNotice = 48;   // баннер уведомления: угол — как у раскрытого (при раскрытии углы не меняются)
    float bannerHoverGrow = 0.04f; // баннер под курсором — больше весь на эту долю, от середины (форма и содержимое)
    float radiusExpanded = 48;
    float gapPadding = 12;
    float margin = 16;
    float hoverGrowWidth = 5;
    float hoverGrowHeight = 1;
    float squeeze = 0.965f;
    // Нажатая кнопка сжимается: маленькая круглая («×», «‹ ›», вкладка, кнопки таймера) — на pressShrink, широкая (плитка,
    // строка, обложка, «Запустить») — на pressShrinkWide. Смена названия песни: прежнее тает к titleSwapOut хода, новое
    // проявляется с titleSwapIn, оба сдвигаются на titleSwapRise pt. Плитка полки влетает из масштаба tileFrom. Файл к острову:
    // вырез тянется на magnetPull расстояния до курсора. Цифры: уходят вниз на rollDrop кегля, размытие до rollBlur кегля.
    // Смена вида: обложка и уведомление по пути размываются до heroArtBlur / heroNoticeBlur pt (на середине)
    float pressShrink = 0.12f, pressShrinkWide = 0.06f, titleSwapOut = 0.45f, titleSwapIn = 0.4f, titleSwapRise = 4, tileFrom = 0.6f;
    float magnetPull = 0.12f, rollDrop = 0.28f, rollBlur = 0.09f, heroArtBlur = 2.5f, heroNoticeBlur = 1.5f;
    float rowGoneScale = 0.96f; // убранная строка уведомлений, тая, сжимается до такого масштаба
    float mediaTextSlide = 8;   // подписи плеера, проявляясь, въезжают слева на столько pt (у баннера новой песни — нет)
    // Плоские круги и капсулы (кнопки плеера и таймера, вкладки, «Запустить») под курсором светлее на hoverFill; подпись,
    // сменяясь на месте, уходит, сжимаясь к swapOutScale, новая растёт из swapInScale, когда прежняя ушла на swapInAfter
    float hoverFill = 0.08f, swapOutScale = 0.96f, swapInScale = 0.92f, swapInAfter = 0.6f;
    float hoverCircleFrom = 0.92f; // серый круг под кнопкой плеера растёт из такой доли
    float magnet = 26;
    float bubbleGap = 7;
    float goo = 11;
    float blur = 8;
    float scaleFrom = 0.9f;
    float shadowOpacity = 0.16f;
    float shadowSigma = 10;
    float shadowOffsetY = 4;
    float shadowRamp = 12; // тень набирается за столько pt роста над закрытым — одна на все виды
    float rimOpacity = 0.07f;
    float rimWidth = 1;
    float contentTop = 16;       // раскрытый: содержимое — от верхнего поля («Остров 2.0»: полосы сверху нет)
    // Шапка раскрытого (03.11, вместо точек страниц): слева переключатель страниц значками (капсула tabHeight в tabInset от
    // углов — концентрично углу карточки), справа — «Очистить» той же высоты; содержимое — на headerGap ниже
    float tabHeight = 28, tabInset = 16, tabSegment = 36, tabThumbInset = 3, tabIcon = 14, tabBadge = 6, headerGap = 10;
    float tabTrack = 0.09f;      // дорожка переключателя — белый столько
    float tabDim = 0.6f;         // значок невыбранной страницы (= secondary)

    float notesBottom = 8;       // уведомления: поле под последней строкой
    float clearText = 12;
    float clearPad = 12;
    float artCompact = 22;
    float artCompactRadius = 5.5f;
    float artCompactInset = 6;   // обложка в капсуле — от торца (значки — в центре полукруга, artCompactX)
    float artCompactX = 4;
    float artRim = 0;            // тонкая светлая кромка обложки (у Apple её нет — 0)
    float art = 53;
    float artRadius = 13.4f;
    // На паузе обложка меньше и темнее: в плеере и в капсуле — свои доли
    float artPausedScale = 0.805f, artPausedDim = 0.46f, artCompactPausedScale = 0.82f, artCompactPausedDim = 0.55f;
    // Переворот обложки при смене песни: перспектива — глубина в сторонах обложки; размытие прежней на ребре и новой сразу
    // после ребра, px; свет новой (прибавка к яркости, доля белого)
    float flipDepth = 32, flipBlurOld = 0.8f, flipBlurNew = 2.5f, flipWash = 0.28f;
    float progressGap = 20, controlsGap = 34; // плеер: полоса — под обложкой, кнопки — под полосой
    float textGap = 12;
    float titleSize = 13;
    float subtitleSize = 12;
    float captionSize = 11;
    float textLineGap = 2;
    float titleFade = 14;  // бегущее название тает у края, за которым спрятан текст
    float marqueeGap = 32; // бегущая строка: промежуток, после которого снова начало названия
    float waveBars = 6;
    float waveCompactX = 12;
    float waveCompactHeight = 14;
    float waveCompactBar = 3;
    float waveCompactGap = 2.5f;
    float waveHeight = 21;
    float waveBar = 1.9f;
    float waveGap = 1.5f;
    float waveFloorDb = -62;
    float waveRangeDb = 52;
    float waveTiltDb = 3;
    float waveGamma = 1.2f;
    float waveMinRange = 0.12f;
    float progressHeight = 5.5f;
    float progressHeightHover = 8;
    float progressHit = 12;
    float timeSize = 10;
    float timeWidth = 26;
    float timeGap = 6;
    float controlSkipDX = 64;
    float controlPlaySize = 37;
    float controlSkipSize = 24.5f;
    float controlHit = 19;
    float pressScale = 0.82f;
    float buttonPressGrow = 0.14f, buttonGlow = 0.42f, buttonPressGlow = 0.6f;
    float hoverCircle = 0.09f;
    float disabledAlpha = 0.3f;
    float button = 32;
    float buttonIcon = 14;
    float timerButton = 44;
    float timerRing = 48;
    float presetHeight = 44;
    float capsuleText = 12;
    // Единая шкала текста острова [05.11, «чутка разнится между окнами»]: двухстрочные виды (уведомление, новая песня, загрузка,
    // снимок, запись, «Положить на полку») — заголовок bannerTitle полужирным, подпись bannerSubtitle, текст уведомления
    // bannerBody; строки списка — rowTitle / rowSubtitle; второстепенный текст — белым secondary, третьестепенный (время) —
    // tertiary
    float bannerTitle = 14, bannerSubtitle = 12, bannerBody = 13, rowTitle = 13, rowSubtitle = 12, secondary = 0.6f, tertiary = 0.45f;
    float tile = 76;
    float tileIcon = 48;
    float tileGap = 4;
    float tileName = 5;   // от подложки до имени
    float tileLine = 13.5f; // строка имени (имя — в две строки, длинное — с многоточием в середине, расширение видно)
    float tilePad = 8;  // подложка под значком плитки — на столько шире значка с каждой стороны
    float tileClose = 18; // «×» в углу подложки под курсором — убрать с полки
    float shelfArrow = 22; // «‹ ›» у края полки, когда ряд длиннее её
    float tileHover = 0.08f, tileSelect = 0.14f; // подложка под курсором и у выбранной — белый столько
    float iconBanner = 40;
    float iconRadius = 9;
    float badge = 16;
    float rowIcon = 32;
    float photoBadge = 0.45f, photoBadgeOut = 2, photoBadgeGap = 1.5f;

    float captureDim = 0.28f, captureTint = 0.22f, captureBorder = 1, captureLabel = 12, captureCorner = 8;
    float captureGrip = 10, captureHandle = 4;
    // Плашка снимка «вживую» [≈ панель снимка экрана macOS, по-Apple]: один ряд-пилюля; поле, высота ряда, промежуток у черты
    // между группами, между кнопками группы, кнопка, шеврон «Сохранить как…», кегль подписи, кегль значка, наименьшая ширина,
    // угол (не больше половины высоты — пилюля), свотч цвета в окошке, бейдж числа недавних и его кегль
    float liveBarPad = 6, liveBarRow = 28, liveBarSpace = 6, liveBarButtonGap = 0, liveBarTool = 28, liveBarSaveChevron = 10;
    float liveBarText = 13, liveBarIcon = 15, liveBarWidth = 0, liveBarRadius = 20, liveBarSwatch = 26, liveBarBadge = 14, liveBarBadgeText = 9.5f;
    // Окошко цвета и толщины — стекло под колодцем, поверх острова: ширина, поле, между рядами, отступ от колодца, угол,
    // высота сегмента
    float livePopWidth = 232, livePopPad = 12, livePopGap = 12, livePopOffset = 3, livePopRadius = 31.25f, livePopSegment = 30;
    float livePopTrackRadius = 16.25f, livePopThumbRadius = 13.75f; // дорожка толщин и выбранная — концентрично углу окошка
    // Окошки-меню (фигуры, размытие, «⋯», цензура, запись) и недавние: ширина, строка, строка с подписью, поле, заголовок;
    // недавние — колонки, миниатюра (ширина, высота), между ними; окно острова — с запасом под самое высокое окошко
    float livePopMenuWidth = 214, livePopRow = 32, livePopRowTall = 46, livePopMenuPad = 6, livePopHeader = 28;
    float livePopCensorWidth = 286, livePopRecordWidth = 246;
    float livePopThumbW = 112, livePopThumbH = 70, livePopThumbGap = 8, livePopMaxHeight = 320;
    float liveTipText = 12, liveTipHeight = 26, liveTipPad = 11, liveTipOffset = 8; // подсказка у кнопки (название и клавиша)
    // Перетекание (render/LiquidMorph.h): зерно в кнопке (доля её стороны вдоль пути); капля на полпути — ширина и зазор (доли
    // меньшей стороны кнопки), длина (доля ширины), когда (доля пружины); перемычка (доля меньшей стороны кнопки) и как далеко
    // она дотягивается в начале закрытия (зазоров окошка); «глоток» кнопки при раскрытии (доля меньшей стороны) и до какого
    // p; как сильно кнопка пружинит, когда капля влилась (рост на единицу хода за кнопку); когда проявляется содержимое
    // (доли пружины), его размытие (pt)
    float livePopSeed = 0.5f, livePopDrop = 1.6f, livePopDropTall = 0.92f, livePopDropGap = 0.12f, livePopDropAt = 0.4f;
    float livePopNeck = 0.75f, livePopNeckReach = 1.6f, livePopGulp = 0.16f, livePopGulpTo = 0.25f, livePopBounce = 0.7f;
    // Капсула под кнопкой окошка (если на плашке у кнопки стекла нет) проявляется до такого хода; окошко ловит нажатия с такого
    // хода; наведённая кнопка плашки — стекло такой силы; подсказка поднимается на столько pt, проявляясь
    float livePopAnchorFade = 0.22f, livePopClickable = 0.6f, liveHoverGlass = 0.45f, liveTipRise = 4;
    float livePopContentFrom = 0.55f, livePopContentTo = 0.95f, livePopBlur = 8;
    float livePopOverhang = 70; // окошко под крайней кнопкой выходит за край плашки: запас окна острова по бокам, pt
    float livePopSeam = 6; // окошко над краем острова: переход стекла кнопок в стекло Пункта управления — полоса внутри у края, pt
    // Лупа у курсора (Kadr): сторона captureLoupeSize pt, увеличение captureLoupeZoom, подпись цвета captureLoupeText
    float captureLoupeSize = 120, captureLoupeZoom = 10, captureLoupeText = 11;
    // Распознавание текста: картинка увеличивается в ocrScale раз (мелкий текст экрана Windows читает плохо); запись —
    // кадров в секунду MP4 и GIF, ширина GIF не больше recordGifWidth
    float ocrScale = 2, recordFps = 30, recordGifFps = 15, recordGifWidth = 960;
    float timerBig = 33;
    float ring = 2.6f;
    float timerRingWidth = 4;
    float hudBar = 100;
    float hudBarHeight = 5;
    float hudIcon = 19; // значок и кольцо слева в капсуле (громкость, язык, таймер, загрузка) — один размер
    float dot = 6;
    // [M iOS 27, записи пользователя IMG_3027/3028, × 0.8: плеер iPhone 412 × 203 pt ↔ наш 330 × 162] раскрытый плеер
    float mediaInset = 16, mediaTop = 19, mediaTextGap = 15, mediaTitle = 14, mediaArtist = 14;
    float plateRadius = 12;      // подложки плиток полки и строк уведомлений (не концентрично карточке — как у Apple)
    float peekArtRadius = 10, shotThumbRadius = 12;
    float iconFill = 1.15f; // значок программы Apple в баннере и строке списка — с полями сетки, один масштаб
    // Таймер iOS 27: выбор времени — линейка (деление на минуту, подписи через 5, указатель посередине), «Запустить таймер»
    // слева внизу, крупное время справа; идёт — капсула: пауза и отмена слева, «Таймер» и время справа
    float rulerPitch = 8, rulerTick = 2.4f, rulerTickY = 48.5f, rulerTickH = 27.5f, rulerLabelSize = 12, rulerLabelY = 37;
    float rulerPointerY = 81.5f, rulerPointerW = 9.6f, rulerPointerH = 8.5f, rulerFade = 34, rulerDim = 0.36f, rulerMax = 120,
          rulerDefault = 15;
    // Горящее деление [M IMG_3027]: к цвету прибавляется свет rulerLit × вспышку (сначала желтеет, потом белеет), вокруг — ореол:
    // гауссово пятно с сигмой rulerHalo, яркость rulerHaloAlpha, цвет rulerHaloColor
    Color rulerLit{2.6f, 1.65f, 0.85f, 1}, rulerHaloColor{1.0f, 0.79f, 0.64f, 1};
    float rulerHalo = 5.3f, rulerHaloAlpha = 1.05f;
    float startX = 16, startY = 93, startH = 32, startPad = 16, startText = 14, startFill = 0.14f;
    float timeRight = 17, pickBaseline = 121, runBaseline = 47, runLabel = 14;
    float runButton = 40, runFirstX = 36, runGap = 6, runGlyph = 19, runTint = 0.31f, runFill = 0.18f;

    template <class F> void eachFloat(F&& f) {
        f("compactHeight", compactHeight);
        f("activeHeight", activeHeight);
        f("capsuleGap", capsuleGap);
        f("idleWidth", idleWidth);
        f("compactWidth", compactWidth);
        f("privacyWidth", privacyWidth);
        f("hudWidth", hudWidth);
        f("layoutWidth", layoutWidth);
        f("hudGap", hudGap);
        f("cardWidth", cardWidth);
        f("bannerHeight", bannerHeight);
        f("noticeLines", noticeLines);
        f("replyHeight", replyHeight);
        f("replyGap", replyGap);
        f("replyRadius", replyRadius);
        f("noticeThumb", noticeThumb);
        f("noticeThumbRadius", noticeThumbRadius);
        f("noticePictureMaxHeight", noticePictureMaxHeight);
        f("noticePictureRadius", noticePictureRadius);
        f("noticePictureGap", noticePictureGap);
        f("noticePictureMax", noticePictureMax);
        f("noticeOpenGap", noticeOpenGap);
        f("radiusNoticeOpen", radiusNoticeOpen);
        f("chargeWidth", chargeWidth);
        f("chargeHeight", chargeHeight);
        f("chargeBattery", chargeBattery);
        f("mediaHeight", mediaHeight);
        f("shelfHeight", shelfHeight);
        f("notesRow", notesRow);
        f("notesRows", notesRows);
        f("timerHeight", timerHeight);
        f("pickerHeight", pickerHeight);
        f("overflow", overflow);
        f("hiddenScale", hiddenScale);
        f("shoulder", shoulder);
        f("radiusCompact", radiusCompact);
        f("radiusBanner", radiusBanner);
        f("radiusNotice", radiusNotice);
        f("bannerHoverGrow", bannerHoverGrow);
        f("radiusExpanded", radiusExpanded);
        f("gapPadding", gapPadding);
        f("margin", margin);
        f("hoverGrowWidth", hoverGrowWidth);
        f("hoverGrowHeight", hoverGrowHeight);
        f("squeeze", squeeze);
        for (auto [key, ptr] : std::initializer_list<std::pair<const char*, float*>>{
                 {"pressShrink", &pressShrink}, {"pressShrinkWide", &pressShrinkWide}, {"titleSwapOut", &titleSwapOut}, {"titleSwapIn", &titleSwapIn},
                 {"titleSwapRise", &titleSwapRise}, {"tileFrom", &tileFrom}, {"magnetPull", &magnetPull}, {"rollDrop", &rollDrop},
                 {"rollBlur", &rollBlur}, {"heroArtBlur", &heroArtBlur}, {"heroNoticeBlur", &heroNoticeBlur}, {"rowGoneScale", &rowGoneScale},
                 {"mediaTextSlide", &mediaTextSlide}, {"hoverFill", &hoverFill}, {"swapOutScale", &swapOutScale}, {"swapInScale", &swapInScale},
                 {"swapInAfter", &swapInAfter}, {"hoverCircleFrom", &hoverCircleFrom}})
            f(key, *ptr);
        f("magnet", magnet);
        f("bubbleGap", bubbleGap);
        f("goo", goo);
        f("blur", blur);
        f("scaleFrom", scaleFrom);
        f("shadowOpacity", shadowOpacity);
        f("shadowSigma", shadowSigma);
        f("shadowOffsetY", shadowOffsetY);
        f("shadowRamp", shadowRamp);
        f("rimOpacity", rimOpacity);
        f("rimWidth", rimWidth);
        f("contentTop", contentTop);
        f("tabHeight", tabHeight);
        f("tabInset", tabInset);
        f("tabSegment", tabSegment);
        f("tabThumbInset", tabThumbInset);
        f("tabIcon", tabIcon);
        f("tabBadge", tabBadge);
        f("headerGap", headerGap);
        f("tabTrack", tabTrack);
        f("tabDim", tabDim);

        f("notesBottom", notesBottom);
        f("clearText", clearText);
        f("clearPad", clearPad);
        f("artCompact", artCompact);
        f("artCompactRadius", artCompactRadius);
        f("artCompactInset", artCompactInset);
        f("artCompactX", artCompactX);
        f("artRim", artRim);
        f("art", art);
        f("artRadius", artRadius);
        f("artPausedScale", artPausedScale);
        f("artPausedDim", artPausedDim);
        f("artCompactPausedScale", artCompactPausedScale);
        f("artCompactPausedDim", artCompactPausedDim);
        f("flipDepth", flipDepth);
        f("flipBlurOld", flipBlurOld);
        f("flipBlurNew", flipBlurNew);
        f("flipWash", flipWash);
        f("progressGap", progressGap);
        f("controlsGap", controlsGap);
        f("textGap", textGap);
        f("titleSize", titleSize);
        f("subtitleSize", subtitleSize);
        f("captionSize", captionSize);
        f("textLineGap", textLineGap);
        f("titleFade", titleFade);
        f("marqueeGap", marqueeGap);
        f("waveBars", waveBars);
        f("waveCompactX", waveCompactX);
        f("waveCompactHeight", waveCompactHeight);
        f("waveCompactBar", waveCompactBar);
        f("waveCompactGap", waveCompactGap);
        f("waveHeight", waveHeight);
        f("waveBar", waveBar);
        f("waveGap", waveGap);
        f("waveFloorDb", waveFloorDb);
        f("waveRangeDb", waveRangeDb);
        f("waveTiltDb", waveTiltDb);
        f("waveGamma", waveGamma);
        f("waveMinRange", waveMinRange);
        f("progressHeight", progressHeight);
        f("progressHeightHover", progressHeightHover);
        f("progressHit", progressHit);
        f("timeSize", timeSize);
        f("timeWidth", timeWidth);
        f("timeGap", timeGap);
        f("controlSkipDX", controlSkipDX);
        f("controlPlaySize", controlPlaySize);
        f("controlSkipSize", controlSkipSize);
        f("controlHit", controlHit);
        f("pressScale", pressScale);
        f("buttonPressGrow", buttonPressGrow);
        f("buttonGlow", buttonGlow);
        f("buttonPressGlow", buttonPressGlow);
        f("hoverCircle", hoverCircle);
        f("disabledAlpha", disabledAlpha);
        f("button", button);
        f("buttonIcon", buttonIcon);
        f("timerButton", timerButton);
        f("timerRing", timerRing);
        f("presetHeight", presetHeight);
        f("capsuleText", capsuleText);
        for (auto [key, ptr] : std::initializer_list<std::pair<const char*, float*>>{
                 {"bannerTitle", &bannerTitle}, {"bannerSubtitle", &bannerSubtitle}, {"bannerBody", &bannerBody}, {"rowTitle", &rowTitle},
                 {"rowSubtitle", &rowSubtitle}, {"secondary", &secondary}, {"tertiary", &tertiary}})
            f(key, *ptr);
        f("tile", tile);
        f("tileIcon", tileIcon);
        f("tileGap", tileGap);
        f("tileName", tileName);
        f("tilePad", tilePad);
        f("tileLine", tileLine);
        f("tileClose", tileClose);
        f("shelfArrow", shelfArrow);
        f("tileHover", tileHover);
        f("tileSelect", tileSelect);
        f("iconBanner", iconBanner);
        f("iconRadius", iconRadius);
        f("badge", badge);
        f("rowIcon", rowIcon);
        f("photoBadge", photoBadge);
        f("photoBadgeOut", photoBadgeOut);
        f("photoBadgeGap", photoBadgeGap);

        f("captureDim", captureDim);
        f("captureTint", captureTint);
        f("captureBorder", captureBorder);
        f("captureLabel", captureLabel);
        f("captureCorner", captureCorner);
        f("captureGrip", captureGrip);
        f("captureHandle", captureHandle);
        f("liveBarPad", liveBarPad);
        f("liveBarRow", liveBarRow);
        f("liveBarSpace", liveBarSpace);
        f("liveBarButtonGap", liveBarButtonGap);
        f("liveBarSaveChevron", liveBarSaveChevron);
        f("liveBarTool", liveBarTool);
        f("liveBarText", liveBarText);
        f("liveBarIcon", liveBarIcon);
        f("liveBarWidth", liveBarWidth);
        f("liveBarRadius", liveBarRadius);
        f("liveBarSwatch", liveBarSwatch);
        f("liveBarBadge", liveBarBadge);
        f("liveBarBadgeText", liveBarBadgeText);
        f("livePopWidth", livePopWidth);
        f("livePopPad", livePopPad);
        f("livePopGap", livePopGap);
        f("livePopOffset", livePopOffset);
        f("livePopRadius", livePopRadius);
        f("livePopTrackRadius", livePopTrackRadius);
        f("livePopThumbRadius", livePopThumbRadius);
        f("livePopMenuWidth", livePopMenuWidth);
        f("livePopRow", livePopRow);
        f("livePopRowTall", livePopRowTall);
        f("livePopMenuPad", livePopMenuPad);
        f("livePopHeader", livePopHeader);
        f("livePopCensorWidth", livePopCensorWidth);
        f("livePopRecordWidth", livePopRecordWidth);
        f("livePopThumbW", livePopThumbW);
        f("livePopThumbH", livePopThumbH);
        f("livePopThumbGap", livePopThumbGap);
        f("livePopMaxHeight", livePopMaxHeight);
        f("liveTipText", liveTipText);
        f("liveTipHeight", liveTipHeight);
        f("liveTipPad", liveTipPad);
        f("liveTipOffset", liveTipOffset);
        f("livePopSegment", livePopSegment);
        f("livePopSeed", livePopSeed);
        f("livePopDrop", livePopDrop);
        f("livePopDropTall", livePopDropTall);
        f("livePopDropGap", livePopDropGap);
        f("livePopDropAt", livePopDropAt);
        f("livePopNeck", livePopNeck);
        f("livePopNeckReach", livePopNeckReach);
        f("livePopGulp", livePopGulp);
        f("livePopGulpTo", livePopGulpTo);
        f("livePopBounce", livePopBounce);
        f("livePopAnchorFade", livePopAnchorFade);
        f("livePopClickable", livePopClickable);
        f("liveHoverGlass", liveHoverGlass);
        f("liveTipRise", liveTipRise);
        f("livePopContentFrom", livePopContentFrom);
        f("livePopContentTo", livePopContentTo);
        f("livePopBlur", livePopBlur);
        f("livePopSeam", livePopSeam);
        f("livePopOverhang", livePopOverhang);
        f("captureLoupeSize", captureLoupeSize);
        f("captureLoupeZoom", captureLoupeZoom);
        f("captureLoupeText", captureLoupeText);

        f("ocrScale", ocrScale);
        f("recordFps", recordFps);
        f("recordGifFps", recordGifFps);
        f("recordGifWidth", recordGifWidth);
        f("timerBig", timerBig);
        f("ring", ring);
        f("timerRingWidth", timerRingWidth);
        f("volumeStep", volumeStep);
        f("volumeFineStep", volumeFineStep);
        f("hudBar", hudBar);
        f("hudBarHeight", hudBarHeight);
        f("hudIcon", hudIcon);
        f("dot", dot);
        f("mediaInset", mediaInset);
        f("mediaTop", mediaTop);
        f("mediaTextGap", mediaTextGap);
        f("mediaTitle", mediaTitle);
        f("mediaArtist", mediaArtist);
        f("plateRadius", plateRadius);
        f("peekArtRadius", peekArtRadius);
        f("shotThumbRadius", shotThumbRadius);
        f("iconFill", iconFill);
        f("rulerPitch", rulerPitch);
        f("rulerTick", rulerTick);
        f("rulerTickY", rulerTickY);
        f("rulerTickH", rulerTickH);
        f("rulerLabelSize", rulerLabelSize);
        f("rulerLabelY", rulerLabelY);
        f("rulerPointerY", rulerPointerY);
        f("rulerPointerW", rulerPointerW);
        f("rulerPointerH", rulerPointerH);
        f("rulerFade", rulerFade);
        f("rulerDim", rulerDim);
        f("rulerMax", rulerMax);
        f("rulerDefault", rulerDefault);
        f("rulerHalo", rulerHalo);
        f("rulerHaloAlpha", rulerHaloAlpha);
        f("startX", startX);
        f("startY", startY);
        f("startH", startH);
        f("startPad", startPad);
        f("startText", startText);
        f("startFill", startFill);
        f("timeRight", timeRight);
        f("pickBaseline", pickBaseline);
        f("runBaseline", runBaseline);
        f("runLabel", runLabel);
        f("runButton", runButton);
        f("runFirstX", runFirstX);
        f("runGap", runGap);
        f("runGlyph", runGlyph);
        f("runTint", runTint);
        f("runFill", runFill);
    }
    float sizeScale() const { return size == "small" ? 0.9f : size == "large" ? 1.12f : 1.0f; }
};
// Акцент (Оформление → Тема → Цвет): ключ и цвет кружка [M] s5
struct AccentSwatch {
    std::string key;
    Color color;
};

// Разметка снимка «вживую» (ui/MarkupDoc, docs/motion-spec.md → «Остров» → «Плашка снимка «вживую»») [инструменты — Kadr и
// «Разметка» Mac] и закреплённый снимок (ui/PinnedShot). Толщины и кегли — pt (на мониторе — × его масштаб)
struct MarkupTheme {
    float handle = 4.5f, hitSlop = 6;                                  // ручки выбранной фигуры, допуск попадания
    float width1 = 2, width2 = 3, width3 = 5;                          // толщины: тонкая, средняя, толстая [дизайн пользователя]
    float blurWeak = 5, blurMedium = 10, blurStrong = 20;              // сила размытия (σ)
    float highlighterAlpha = 0.38f, highlighterWidth = 4;              // маркер: прозрачность и толщина (× толщины)
    float textSmall = 16, textMedium = 24, textLarge = 36;             // кегль текста — по толщине [≈ Kadr]
    float stepRadius = 14, loupeZoom = 2, arrowHead = 4.5f;            // нумерация, лупа (во сколько раз), наконечник (× толщины)
    float textOverlay = 0.45f;                                         // Live Text: насколько темнеет картинка вокруг строк
    float pinCorner = 10, pinMin = 80, pinText = 12;                   // закреплённый снимок: угол, наименьшая сторона, подпись, pt
    template <class F> void eachFloat(F&& f) {
        f("handle", handle); f("hitSlop", hitSlop); f("width1", width1); f("width2", width2); f("width3", width3);
        f("blurWeak", blurWeak); f("blurMedium", blurMedium); f("blurStrong", blurStrong); f("highlighterAlpha", highlighterAlpha);
        f("highlighterWidth", highlighterWidth); f("textSmall", textSmall); f("textMedium", textMedium); f("textLarge", textLarge);
        f("stepRadius", stepRadius); f("loupeZoom", loupeZoom); f("arrowHead", arrowHead); f("textOverlay", textOverlay);
        f("pinCorner", pinCorner); f("pinMin", pinMin); f("pinText", pinText);
    }
};

struct Theme {
    std::string appearance = "auto";
    // Акцент: "multicolor" (как у Mac — системный синий), "blue", "purple", "pink", "red", "orange", "yellow", "green",
    // "graphite". Цвета, замеренные при синем акценте, для другого пересчитываются (Config.cpp → accentize)
    std::string accent = "multicolor";
    std::vector<AccentSwatch> accents;
    // Язык интерфейса TahoeShell: "auto" — как у Windows, "ru", "en" (core/Lang.h)
    std::string language = "auto";
    // «Оформление значков и виджетов»: "default" | "dark" | "clear" | "tinted" — стиль значков Apple (platform/AppleIcons.h)
    std::string iconAppearance = "default";
    // «Цвет папок»: "auto" (цветом акцента) или ключ акцента
    std::string folderColor = "auto";
    // Значки из App Store для программ без значка Apple (platform/AppStoreIcons): названия программ уходят в поиск App
    // Store, поэтому — только по согласию пользователя
    bool appStoreIcons = false;
    // [M] Множитель к масштабу Windows. 1 — как на Mac: Mac пользователя на том же мониторе 1920×1080 рисует
    // 1 pt = 1 px (строка меню 13 px, ячейка Пункта управления 64 px) и не подгоняет интерфейс под размер экрана
    float uiScale = 1.0f;
    std::vector<std::wstring> fontFamilies{L"SF Pro", L"SF Pro Text", L"Segoe UI Variable Text", L"Segoe UI"};
    TypographyTheme typography;
    DockTheme dock;
    MenuBarTheme menuBar;
    IslandTheme island;
    MarkupTheme markup;
    MenuTheme menu;
    GlassStyle glassDark, glassLight;
    GlassStyle menuGlassDark, menuGlassLight;
    GlassStyle spotlightGlassDark, spotlightGlassLight; // Spotlight — стекло меню со своим материалом
    GlassStyle controlGlassDark, controlGlassLight;
    GlassStyle windowGlassDark, windowGlassLight; // окна-стекло (галерея элементов управления)
    GlassStyle windowSidebarGlassDark, windowSidebarGlassLight; // их боковая панель (розовее и ровнее по светлоте)
    GlassStyle galleryTileGlassDark, galleryTileGlassLight;     // плитки в галерее — «стекло на стекле»
    GlassStyle editSlotGlassDark, editSlotGlassLight;           // пустые ячейки Пункта управления в режиме правки
    GlassStyle editBadgeGlassDark, editBadgeGlassLight;         // кружки «−» у модулей в режиме правки
    GlassStyle switcherGlassDark, switcherGlassLight;           // переключатель программ (Alt+Tab)
    GlassStyle islandGlass;                                     // кнопки и вкладки «Острова» — тёмное стекло над чёрным
    ControlCenterTheme controlCenter;
    SliderTheme slider;
    GalleryTheme gallery;
    DesktopWindowsTheme desktopWindows;
    SpotlightTheme spotlight;
    AppSwitcherTheme appSwitcher;
    AppExposeTheme appExpose;
    TrayPopupTheme trayPopup;
    StackTheme stack;
    WindowPreviewTheme windowPreview;
    PanelTheme panel;
    SettingsTheme settings;
    PrefsTheme prefs;                                           // приложение «Системные настройки» (src/settings)
    FrameTheme frame;                                           // каркас окон-приложений (ui/AppWindow): панель инструментов, углы
    GlassStyle prefsColumnGlassDark, prefsColumnGlassLight;     // его колонка окна под боковой панелью
    GlassStyle prefsSidebarGlassDark, prefsSidebarGlassLight;   // и плавающая боковая панель
    // Окно не в фокусе [M]: стекло не просвечивает — ровный цвет (обои больше не видны)
    GlassStyle prefsColumnGlassDarkInactive, prefsColumnGlassLightInactive, prefsSidebarGlassDarkInactive, prefsSidebarGlassLightInactive;
    // Фон окна: только Lab-материал («lab») — от среднего цвета обоев под всем окном; без него — ровный windowGlass
    GlassStyle prefsWindowGlassDark, prefsWindowGlassLight;
    // Светлое содержимое (над тёмным стеклом): подписи «светятся» поверх стекла
    VibrantColors vibrantLight = [] {
        VibrantColors v;
        v.plusLighter = true;
        v.label = Color{0.6f, 0.6f, 0.6f, 1};
        v.tileSubtitle = Color{0.5f, 0.5f, 0.5f, 1};
        v.secondary = Color{0.42f, 0.42f, 0.42f, 1};
        v.tertiary = Color{0.3f, 0.3f, 0.3f, 1};
        v.fill = Color{1, 1, 1, 0.25f};
        v.trackDark = Color{0, 0, 0, 0.10f};
        return v;
    }();
    // Тёмное содержимое (над светлым стеклом) — обычным наложением
    VibrantColors vibrantDark = [] {
        VibrantColors v{{0, 0, 0, 0.85f}, {0, 0, 0, 0.6f}, {0, 0, 0, 0.5f}, {0, 0, 0, 0.3f},
                        {0, 0, 0, 0.08f}, {0, 0, 0, 0.10f}, {0, 0, 0, 0.10f}, {1, 1, 1, 1},
                        {0, 0, 0, 0.06f}, {0, 0, 0, 0.10f}, {0, 0, 0, 0.10f}, {0, 0, 0, 0.15f}};
        v.glyph = Color{0, 0, 0, 0.85f};
        v.glyphSecondary = Color{0, 0, 0, 0.3f};
        v.chevron = Color{0, 0, 0, 0.35f};
        v.button = Color{0, 0, 0, 0.08f};
        v.placeholder = Color{0, 0, 0, 0.05f};
        return v;
    }();
    std::wstring spotlightHotkey = L"Alt+Space";
    // Что Spotlight показывает в результатах (user.json → theme.spotlight.results): «Системные результаты» Mac
    struct {
        bool apps = true, settings = true, actions = true, folders = true, files = true, calc = true;
    } spotlightResults;
    bool captureVisible = true; // панели видны на скриншотах и демонстрации экрана (фон стекла — рабочий стол + окна под панелями)
    int desktopMaxFps = 30;     // живые обои (Wallpaper Engine и т.п.) под стеклом — не чаще стольких кадров в секунду
    TooltipGlass tooltipGlass;
    Palette dark, light;
    bool fpsOverlay = false;
    bool statsLog = false;
    GlassDebug glassDebug = GlassDebug::Off;
    // [M] «Непрерывные» углы скруглённых прямоугольников Tahoe: показатель суперэллипса (2 — обычная дуга)
    float cornerExponent = 2.6f;
    float scrollLine = 20.0f;   // pt на одну «строку» прокрутки колесом (строк за щелчок — из настроек Windows)
    board::Options board;
    bool finderEnabled=false; // opt-in for Dock and Spotlight only
    bool desktopMenu = true;    // правый клик по рабочему столу — меню Finder вместо меню Windows
    // «Рабочий стол и Dock» (Системные настройки): двойное нажатие на строку заголовка окна — "zoom" (развернуть, как
    // Windows), "fill" (заполнить экран), "minimize" (убрать в Dock), "none"; нажатие на обои открывает рабочий стол;
    // активные углы — левый верхний, правый верхний, левый нижний, правый нижний ("" — ничего)
    std::string titleDoubleClick = "zoom";
    bool revealDesktopOnClick = false;
    // «Развёрнутые окна → Погружение» (Рабочий стол и Dock; по мотивам MyDockFinder): развёрнутое окно занимает весь экран
    // под строкой меню — Dock места не держит и уступает активному развёрнутому окну (выезжает от края экрана), а строка
    // меню продолжает верх окна, которое под ней (theme.menuBar.immersive*). false — как у Mac: окно до Dock
    bool immersive = false;
    // «Звук» (Системные настройки): «Звуковые эффекты интерфейса» и «Подавать звуковой сигнал при изменении громкости»
    bool uiSounds = true;
    bool volumeFeedback = false;
    std::array<std::string, 4> hotCorners;
    // «Сочетания клавиш…» Mission Control: для Mission Control, окон приложения и рабочего стола — клавиша ("f11",
    // "ctrl+up", "rshift"…) и кнопка мыши ("right", "middle", "x1", "x2"); "" — нет
    struct Mission {
        bool enabled=true,group=false,previews=true,minimized=true,allScreens=true,close=true;
        bool operator==(const Mission&) const=default;
    } mission;
    struct MissionShortcut {
        std::string key, mouse;
    };
    std::array<MissionShortcut, 3> missionShortcuts;
    // Цветовые профили мониторов (как у macOS): код модели → файл ICC в папке config. Содержимое окон пересчитывается
    // из sRGB в профиль монитора; без профиля — цвета уходят на монитор как есть
    std::vector<std::pair<std::wstring, std::wstring>> colorProfiles;
    // Тень окон Windows в фоне стекла: две гауссовы тени {непрозрачность, сигма px, сдвиг вниз px}
    std::array<float, 6> windowShadowActive{0.175f, 12.6f, -0.6f, 0.229f, 19.1f, 33.5f};
    std::array<float, 6> windowShadowInactive{0.158f, 6.6f, 1.7f, 0.139f, 18.6f, 35.4f};
};

struct Motion {
    motion::Tuning effects;
    SpringParams smooth{0.5, 1.0}, snappy{0.5, 0.85}, bouncy{0.5, 0.7}, interactive{0.15, 0.86};
    double restDistance = 0.001;
    double caretBlink = 0.53;       // курсор ввода (Spotlight, поиск в настройках): полупериод мигания, с
    SpringParams switchKnob{0.24, 0.82}; // «таблетка» переключателя в настройках
    SpringParams scroll{0.30, 1.0};      // прокрутка колесом: видимое положение догоняет цель
    struct {
        SpringParams magnifyEnter{0.18, 0.95}, magnifyExit{0.14, 1.0};
        bool launchBounce = true;   // «Анимировать открывающиеся программы»
        double launchHeightTiles = 0.28, launchPeriod = 0.65, launchTimeout = 12.0;
        // «Требую внимания» — затухающая серия прыжков, как у мячика (motion-spec): высота первого, во сколько раз ниже
        // каждый следующий, сколько прыжков в серии, время первого; серия — раз в repeat с, не больше maxSeries раз
        double attentionHeightTiles = 1.08, attentionDecay = 0.5, attentionFirstPeriod = 0.47, attentionRepeat = 2.0;
        int attentionBounces = 3, attentionMaxSeries = 5;
        double pressDarken = 0.56;
        SpringParams press{0.0, 1.0};
        SpringParams slot{0.38, 0.9};
        SpringParams tooltipFade{0.12, 1.0}, tooltipMove{0.12, 1.0};
        SpringParams dot{0.25, 1.0};
        bool autohide = false;
        double autohideShowDelay = 0.5, autohideHideDelay = 0.35;
        double moveDelay = 0.4; // курсор у края другого монитора столько, с — Dock переезжает туда
        SpringParams autohideSlide{0.45, 1.0};
        double poofDuration = 0.35;
        SpringParams flyBack{0.36, 1.0}; // отпущенный над Dock значок летит на своё место
        // «Пружинящие» значки: файл держат над значком delay с — значок мигает blinks раз (период blinkPeriod) и
        // срабатывает (окно программы вперёд, свёрнутое — разворачивается, папка — открывается)
        struct {
            bool enabled = true;
            double delay = 0.4, blinkPeriod = 0.1;
            int blinks = 2;
        } springLoad;
        UINT hoverCheckMs = 120; // как часто увеличенный Dock сверяет положение курсора
        // Окна программы при наведении (theme.dock.windowPreviews): курсор задержался на значке previewDelay с — панель окон;
        // ушёл и с значка, и с панели — она закрывается через previewCloseDelay с (успеть перевести курсор со значка на панель)
        double previewDelay = 0.5, previewCloseDelay = 0.35;
        SpringParams previewMorph{0.34, 0.86};  // панель переезжает к соседнему значку и меняет размер
        SpringParams previewFade{0.16, 1.0};    // содержимое другой программы проявляется
        SpringParams previewLift{0.22, 0.8};    // картинка окна под курсором чуть подрастает
        double previewLiftScale = 1.035;
        // Курсор в «треугольнике» к панели — она не переключается на значок под ним и не закрывается, пока он приближается;
        // замер (остановился) aimHold с — переключается. Уйти из Dock к панели — не дольше aimMax с
        double previewAimHold = 0.25, previewAimMax = 1.2;
        double previewAimLookback = 0.08; // вершина треугольника — где курсор был столько с назад (откуда пошёл)
        // «Джинн» при сворачивании: длительность, доля времени на вытягивание воронки, начало втягивания,
        // форма горлышка, начало растворения
        struct {
            bool enabled = true;
            double duration = 0.45, pullFraction = 0.47, slideStart = 0.4, fadeStart = 0.9;
        } genie;
    } dock;
    struct {
        SpringParams open{0.10, 1.0}, close{0.20, 1.0};
        std::string style = "reveal";
        double blink = 0.065;
        double submenuDelay = 0.08;
        double asyncWait = 0.15; // подменю, чьи пункты приходят позже: дольше — сначала «Загрузка…»
        double clickToOpen = 0.30; // меню на нажатии: отпустили быстрее, не сдвинув мышь, — щелчок, меню остаётся открытым
        double typeSelectPause = 1.0; // набор букв в меню (type-select): пауза дольше — набор заново
        SpringParams barTextColor{0.35, 1.0};
        SpringParams barImmersive{0.35, 1.0}; // строка меню перенимает цвет развёрнутого окна под ней и отдаёт обратно
        // Автоскрытие строки меню: курсор у верхнего края дольше barShowDelay — выезжает; ушёл — уезжает через barHideDelay
        double barShowDelay = 0.15, barHideDelay = 0.25;
        SpringParams barSlide{0.30, 1.0};
    } menu;
    struct {
        SpringParams open{0.10, 1.0}, close{0.14, 1.0};
        double appearScale = 0.97;
        SpringParams detailOpen{0.32, 0.86}, detailClose{0.26, 1.0};
        SpringParams press{0.12, 1.0}, toggle{0.22, 1.0};
        double pressScale = 0.95;
        SpringParams hoverIn{0.35, 1.0}, hoverOut{0.25, 1.0};
        double hoverDelay = 0.08;   // свечение отзывается на курсор с задержкой, с
        // [M] значок на конце ползунка подскакивает, когда ручка доходит до края: рост на amplitude за ~0.23 с,
        // затем возврат с просадкой ~6 % ниже обычного и успокоение к ~0.6 с
        SpringParams endBounceUp{0.30, 1.0}, endBounceDown{0.45, 0.6};
        double endBounceAmplitude = 0.31;
        // Режим правки: кружки «−», пустые ячейки и затемнение экрана идут вместе с появлением галереи (galleryOpen,
        // galleryClose, вырастает из galleryScale). Модули при перестановке едут пружиной move, поднятый модуль — lift
        SpringParams edit{0.16, 1.0}, editSlots{0.32, 1.0}, move{0.30, 0.86}, lift{0.16, 0.9}, remove{0.18, 1.0};
        SpringParams resize{0.32, 0.9}; // смена размера модуля (меню «Размер»): форма перетекает, содержимое — сменяется
        SpringParams galleryOpen{0.22, 1.0}, galleryClose{0.18, 1.0};
        double galleryScale = 0.97;
        double editSlotsDelay = 0;
        double slotsReappear = 1.0;  // [M] rec16: ячейки удалённого модуля пустеют и проявляются кругами через ~1 с
        double dragThreshold = 4;    // pt: столько надо сдвинуть мышь с зажатой кнопкой, чтобы модуль «оторвался»
    } controlCenter;
    struct {
        SpringParams show{0.10, 1.0}, hide{0.08, 1.0}, hideCollapse{0.16, 1.0}, expand{0.20, 0.90}, collapse{0.36, 1.0};
        SpringParams browseExpand{0.31, 0.82}; // панель режима раскрывается из строки
        SpringParams openWidth{0.18, 0.55};    // появляясь, строка сужается к своей ширине (с лёгким перелётом)
        double expandWidth = 1.0;
        double openWidthFrom = 1.095; // [M] строка появляется шире во столько раз
        double closeScale = 0.9;      // [M] уходя, уменьшается к середине
        // Кнопки режимов [M]: повели мышью — через buttonsDelay строка укорачивается (buttonsBar), ещё через buttonsCircles
        // из-под её края выходят круги — каждый своей пружиной (ближний — buttonsFirst, дальний — buttonsLast, затухание
        // buttonsDamping); перемычка круга i тает с liquidFrom + i·liquidStep за liquidTime (с от начала выхода). Значки
        // кругов проявляются с glyphFrom за glyphTime. Напечатали — через buttonsBackDelay круги уходят в строку
        // (buttonsBack; перемычки нарастают за liquidMerge), строка удлиняется (buttonsBarBack); результаты раскрываются,
        // когда от укорочения строки осталось resultsAfterBar; в панель режима — buttonsAbsorb
        SpringParams buttonsBar{0.36, 0.63}, buttonsBarBack{0.32, 1.0}, buttonsBack{0.16, 1.0}, buttonsAbsorb{0.35, 1.0};
        double buttonsFirst = 0.23, buttonsLast = 0.55, buttonsDamping = 0.65;
        double buttonsDelay = 0.055, buttonsCircles = 0.05, buttonsBackDelay = 0.08;
        double liquidFrom = 0.22, liquidStep = 0.03, liquidTime = 0.14, glyphFrom = 0.26, glyphTime = 0.16;
        double liquidMerge = 0.05, resultsAfterBar = 0.15;
    } spotlight;
    struct {
        double tooltipDelay = 0.6;  // подсказка значка в полосе скрытых значков, с
    } trayPopup;
    // Переключатель программ: быстрое Alt+Tab (отпустили раньше showDelay) переключает без панели [≈]; выбор сделан —
    // панель гаснет за fadeOut с, smoothstep [M] rec23
    struct {
        double showDelay = 0.1, fadeOut = 0.21;
    } appSwitcher;
    // «Показать все окна»: вход и выход за duration с (smoothstep); картинок окон ждём не дольше waitFrames с
    struct {
        double duration = 0.24, waitFrames = 0.25;
    } appExpose;
    // Окна оболочки на TahoeWindow («Об этом компьютере», «Свойства», «Параметры вида») [M] «Об этом Mac»: появляются,
    // вырастая из openScale и проявляясь (open), уходят, уменьшаясь к closeScale и угасая (close)
    struct {
        SpringParams open{0.157, 1.0}, close{0.157, 1.0};
        double openScale = 0.98, closeScale = 0.98;
    } windows;
    // Открытие и закрытие окон программ (ui/WindowTransition, motion-spec «Открытие и закрытие окон»)
    struct {
        bool enabled = true;
        SpringParams spring{0.157, 1.0};
        double scale = 0.98;
        double openSkip = 0.025, openDuration = 0.11, closeDuration = 0.165;
        bool respectWindows = true;
        std::string openStyle = "classic", resizeStyle = "system";
        std::string closeStyle = "classic";
        CloseTuning closeTuning;
        double hold = 0.05, holdMax = 0.25, settleQuiet = 0.04; // окно дорисовывается спрятанным: не меньше, не больше, сколько без новых кадров, с
        double fillDark = 32, fillLight = 243; // подложка под картинкой окна (его материала Windows на картинке нет), серый 0…255
        double unhideMargin = 0.02;  // настоящее окно возвращается на столько позже конца анимации
        double alertGrow = 0.2, alertSettle = 0.15, alertPeak = 1.15, alertPower = 1.7; // окно-предупреждение: рост и откат
        double shadow[3] = {0.24, 13.0, 12.0}; // непрозрачность, сигма и сдвиг вниз тени окна Windows, px при 100 %
    } windowTransition;
    // Ползунок — один на всю оболочку (ui/Slider.h): зажатая ручка становится стеклом и обратно
    struct {
        SpringParams knobGlass{0.12, 1.0};
    } slider;
    // «Остров» (ui/Island, docs/motion-spec.md → «Остров»)
    struct {
        SpringParams appear{0.40, 0.80}, vanish{0.30, 1.0}, open{0.47, 0.84}, close{0.40, 0.94}, bubble{0.50, 0.70};
        SpringParams contentIn{0.24, 0.90}, contentOut{0.12, 1.0}, hover{0.15, 0.86}, press{0.08, 1.0}, magnet{0.25, 0.80};
        SpringParams pressUp{0.30, 0.75}; // отпустили остров — мягче нажатия, с лёгким отскоком (как стеклянные кнопки)
        SpringParams tileOut{0.22, 1.0};  // убранная плитка полки или строка уведомлений тает на своём месте
        // «Толчок» выреза — начальная скорость (пик ~0.75 «наведения»); бросок баннера — быстрее стольких pt/с смахивает и
        // короче порога; цифры: прежняя уходит за rollOut, новая — с rollInDelay за rollIn, с
        double bumpKick = 30.0, swipeFlick = 600.0, rollOut = 0.09, rollInDelay = 0.05, rollIn = 0.22;
        // Сообщение острова («Скопировано») держится confirmHold; таймер дозвенел — timerDoneHold; заслонённый баннер ждёт
        // не меньше bannerHoldMin, с
        double confirmHold = 1.8, timerDoneHold = 9.0, bannerHoldMin = 0.8;
        double rollFresh = 0.25; // цифры, которых не было на экране дольше, — встают сразу, без прокрутки, с
        SpringParams tile{0.35, 0.75}, artFade{0.30, 1.0}, reduced{0.12, 1.0}, level{0.20, 1.0}, bump{0.30, 0.55};
        SpringParams captureDim{0.20, 1.0}; // «Снимок экрана»: замёрзший экран темнеет
        SpringParams buttonDown{0.10, 1.0}, buttonUp{0.38, 0.55}; // стеклянная кнопка раздувается под пальцем и пружинит обратно
        SpringParams captureHandles{0.18, 1.0}; // ручки рамки проявляются, когда область отпустили
        SpringParams captureHover{0.16, 1.0};   // «вживую»: подсветка окна под курсором плывёт к следующему [≈ Kadr]
        SpringParams tab{0.30, 0.82};       // «таблетка» переключателя страниц едет к выбранной
        SpringParams tileSlide{0.32, 0.86}; // плитки полки съезжают на место убранной
        // «Пауза ↔ играть» [M IMG_3028]: прежний символ за glyphOut, с, сжимается до glyphFrom и тускнеет до glyphDim; новый
        // растёт из glyphFrom (glyphIn, перелёт ≈ 12 %) и разгорается (glyphFade)
        SpringParams glyphIn{0.40, 0.56}, glyphFade{0.52, 1.0};
        double glyphOut = 0.075, glyphFrom = 0.34, glyphDim = 0.45;
        // Обложка на паузе [M IMG_3028]: уменьшается с отскоком (artPause) и темнеет (artDim), при «играть» — обратно
        SpringParams artPause{0.42, 0.62}, artDim{0.29, 0.78};
        // Смена песни в плеере [M IMG_3036]: обложка переворачивается (artFlip — 180° с перелётом); новая сторона — из размытия
        // (держится flipBlurHold, с, потом уходит за flipBlurFade) и света (уходит за flipWashFade)
        SpringParams artFlip{0.77, 0.70};
        double flipBlurHold = 0.15, flipBlurFade = 0.45, flipWashFade = 0.38;
        // Кнопки «назад/вперёд» [M IMG_3036]: треугольники сменяются за skipShift, с, потом символ подпрыгивает (skipBounce,
        // толчок skipKick — пик ≈ 5 %)
        // Передний треугольник гаснет к доле пути skipOut; новый растёт с доли skipIn от точки за основанием (skipFrom — доли
        // треугольника)
        // Новый встаёт на место тусклее на skipDim и разгорается (постоянная времени skipGlow, с)
        double skipShift = 0.2, skipKick = 1.54, skipOut = 0.62, skipIn = 0.1, skipFrom = 0.27, skipDim = 0.36, skipGlow = 0.115;
        SpringParams skipBounce{0.5, 0.85};
        // Линейка таймера [M IMG_3027]: деление под указателем, пока линейку двигают, вспыхивает (tickLit) и гаснет (tickFade);
        // колесо и щелчок «держат» её столько, с (tickHold)
        SpringParams tickLit{0.157, 1.0}, tickFade{0.34, 1.0};
        // Окошки плашки снимка перетекают из кнопки и обратно тем же путём (render/LiquidMorph.h): ход раскрытия, закрытия
        // и прежнего окошка, когда открыли другое (втягивается быстрее — два стекла рядом не наползают). Закрываясь, окошко
        // тянется к точке внутри кнопки (livePopOutThrough хода за ней) — втягивается с разгоном; влилось — кнопка
        // пружинит к покою (livePopSettle). «Глоток» раскрытия (кнопка вспухает) гаснет, закрываясь, пружиной livePopPuff
        SpringParams livePopIn{0.50, 0.88}, livePopOut{1.15, 1.0}, livePopSwap{0.55, 1.0}, livePopSettle{0.30, 0.6}, livePopPuff{0.12, 1.0};
        double livePopOutThrough = 0.95;
        SpringParams liveSelect{0.30, 0.82}; // выбранное переезжает: линза инструмента, «таблетка» сегмента, кольцо цвета
        SpringParams liveTip{0.20, 1.0};     // подсказка у кнопки плашки проявляется
        double liveTipDelay = 0.5;           // курсор на кнопке столько — подсказка, с [≈ Kadr]
        double liveTipWarm = 0.4;            // подсказка была видна так недавно — у соседней кнопки сразу, с [≈ macOS]
        double liveToastHold = 1.8, liveToastBusy = 8.0; // сообщение под плашкой держится; долгое дело «…» — не дольше, с
        double tickHold = 0.35;
        double hoverDelay = 0.18, leaveDelay = 0.30, revealDelay = 0.06, contentDelay = 0.13, collapseDelay = 0.06, cascade = 0.03;
        // Хореография: новое содержимое — когда прежнее ушло (contentGone) и форма прошла revealAt пути; сворачивание формы
        // ждёт, пока уходящее содержимое не станет прозрачнее collapseAt (но не дольше collapseMax)
        // Смена на месте (страница открытой карточки, содержимое капсулы той же высоты) — новое, когда прежнее прозрачнее swapGone
        double revealAt = 0.5, contentGone = 0.02, swapGone = 0.12, collapseAt = 0.6, collapseMax = 0.08;
        double startHold = 2.7;             // запустили таймер — идущий раскрыт столько, с
        double bannerHold = 4.5, bannerHoldQueued = 2.2, hudHold = 1.5, peekHold = 3.0, shotHold = 6.0, chargeHold = 2.5, pausedHold = 30.0,
               goneDelay = 1.0;
        double downloadStale = 30.0; // загрузка не растёт столько секунд — пауза или брошена: из острова уходит (растёт снова — вернётся)
        // Уведомления, пришедшие во время игры в монопольном полноэкранном режиме, — после неё: не больше стольких баннеров
        // (по программе — последнее со счётчиком), прочитанные и убранные за это время — не показываются
        double missedBanners = 3.0;
        double notifyOpenWait = 1.5; // нажали на уведомление: программа не вышла вперёд за столько секунд — её окно вперёд самим
        double progressTick = 0.25, notifyPoll = 3.0, notifyPollFast = 1.0, marqueeSpeed = 30.0, marqueePause = 1.5, spin = 1.1;
        double waveAttack = 0.018, waveRelease = 0.09, waveCeilFall = 1.2, waveFloorRise = 2.4, waveStale = 0.2;
        double waveFps = 60; // волна — не чаще стольких кадров в секунду (шаг — по сообщению о звуке); 0 — каждый кадр монитора
        // Полоса положения: после своей перемотки — ждать, пока программа догонит (не дольше seekSettle, с); расхождения с
        // нашими часами меньше positionSlack, с, — не дёргать полосу. Кнопка плеера серая, только если «нельзя» дольше
        // buttonOffDelay, с (при смене трека программа на миг их выключает)
        double seekSettle = 3.0, positionSlack = 0.75, buttonOffDelay = 0.5;
    } island;
    // Закреплённый снимок (ui/PinnedShot)
    struct {
        SpringParams hover{0.15, 1.0}, press{0.08, 1.0}, bar{0.30, 0.86}, select{0.18, 1.0}, pinZoom{0.22, 1.0};
        double toastHold = 1.6; // «Скопировано» держится, с
    } markup;
    // «Системные настройки» (src/settings, docs/motion-spec.md → «Системные настройки»)
    struct {
        SpringParams sheetOpen{0.30, 0.90}, sheetClose{0.22, 1.0}; // лист и предупреждение: появление и уход
        SpringParams hover{0.15, 1.0}, press{0.08, 1.0};           // подсветка под курсором и нажатие
        SpringParams segment{0.28, 0.86};                          // плашка выбранного сегмента едет к новому
        SpringParams check{0.12, 1.0};                             // флажок и радиокнопка
        SpringParams switchKnob{0.07, 1.0}, switchColor{0.12, 1.0}; // переключатель: «таблетка» и цвет дорожки
        SpringParams edge{0.20, 1.0};                              // заголовок панели инструментов и край прокрутки
        SpringParams scrollbarShow{0.10, 1.0}, scrollbarHide{0.30, 1.0}; // полоса прокрутки «При прокручивании»: появление и угасание
        double scrollbarHideDelay = 1.0;                           // гаснет после прокрутки через, с
        double spinnerPeriod = 1.0;                                // оборот индикатора ожидания, с
        double searchDelay = 0.0;                                  // поиск отвечает сразу
        double displayRevert = 15.0;                               // разрешение экрана вернётся через, с
    } prefs;
    // Каркас окон-приложений (ui/AppWindow, docs/motion-spec.md → «Каркас окна-приложения»): элементы панели инструментов
    struct {
        SpringParams toolHover{0.15, 1.0}, toolPress{0.08, 1.0}; // подсветка элемента под курсором и нажатие
        SpringParams toolSegment{0.28, 0.86};                    // «таблетка» выбранного сегмента едет к новому
        SpringParams searchOpen{0.32, 0.86};                     // поле поиска справа: 36 → 220 и обратно
    } frame;
};

class Config {
public:
    // Читает motion.json и theme.json из каталога. При ошибке разбора оставляет прежние значения.
    bool load(const std::wstring& dir);
    const Theme& theme() const { return theme_; }
    const Motion& motion() const { return motion_; }
    const std::wstring& dir() const { return dir_; }
    // Ассистент первого запуска (setup/SetupWindow): разделы theme.json → setup и motion.json → setup как есть — числа
    // он читает сам, по умолчанию — те же, что в конфиге
    const Json& setupTheme() const { return setupTheme_; }
    const Json& setupMotion() const { return setupMotion_; }
    // Finder (src/finder): разделы theme.json → finder и motion.json → finder как есть — числа он читает сам
    // (finder/FinderTheme), по умолчанию — те же, что в конфиге
    const Json& finderTheme() const { return finderTheme_; }
    const Json& finderMotion() const { return finderMotion_; }

    // Тёмное ли оформление сейчас: тема Windows (или --appearance).
    // Значение кэшируется; refreshAppearance() — при WM_SETTINGCHANGE и после load().
    bool isDark() const { return dark_; }
    // Оформление поверх настроек (--appearance): не пишется в user.json, переживает перечитывание конфига
    void forceAppearance(std::string a) {
        forcedAppearance_ = std::move(a);
        refreshAppearance();
    }
    void refreshAppearance();
    // Акцент поверх настроек (--accent): только в памяти, для снимков и проверок
    void forceAccent(std::string a) { forcedAccent_ = std::move(a); }
    // Стиль значков поверх настроек (--icon-style): только в памяти, для снимков и проверок
    void forceIconAppearance(std::string s) { forcedIconAppearance_ = std::move(s); }

    // Переключатели отладки из меню трея (живут до следующей перезагрузки конфига)
    void setFpsOverlay(bool on) { theme_.fpsOverlay = on; }

    // Личные настройки (user.json): путь вида "theme.dock.magnification". После записи нужен load().
    void setUser(const std::string& path, Json value);
    const Json& user(const std::string& path) const;
    static std::wstring userPath();
    bool userFileChanged() const;
    void setGlassDebug(GlassDebug mode) { theme_.glassDebug = mode; }
    // Ползунки «Размер» и «Размер увеличения» Системных настроек тянут — Dock меняется сразу, только в памяти
    void setDockLive(float iconSize, bool magnification, float magnifiedSize) {
        theme_.dock.iconSize = std::clamp(iconSize, theme_.dock.minIconSize, theme_.dock.maxIconSize);
        theme_.dock.magnification = magnification;
        theme_.dock.magnifiedSize = std::max(magnifiedSize, theme_.dock.iconSize);
    }
    // Живое изменение размера Dock (перетаскивание разделителя); сохранение — setUser + load()
    void setDockIconSizeLive(float iconSize) {
        float k = theme_.dock.magnifiedSize / std::max(1.0f, theme_.dock.iconSize);
        theme_.dock.iconSize = iconSize;
        theme_.dock.magnifiedSize = iconSize * k;
    }
    void setAutohideForTest(bool on) { motion_.dock.autohide = on; }
    void setMenuBarAutohideForTest(std::string mode) { theme_.menuBar.autohide = std::move(mode); }
    void setLayoutIndicatorForTest(bool enabled) { theme_.menuBar.showKeyboardLayout = enabled; }
    void setShowRecentsForTest(bool on) { theme_.dock.showRecents = on; }
    void setDockEdgeForTest(DockEdge e) { theme_.dock.position = e; }
    void setUserForTest(const std::string& path, Json v) { user_.setPath(path, std::move(v)); } // только в памяти
    // Снимки и самопроверка ассистента первого запуска: как на новом ПК — без личных настроек (user.json не читается)
    void ignoreUserForTest(bool on) { ignoreUser_ = on; }
    void setMissionShortcutsForTest(std::array<Theme::MissionShortcut, 3> s) { theme_.missionShortcuts = std::move(s); }
    // Самопроверка «Рабочего стола и Dock» (только в памяти)
    void setImmersiveForTest(bool on) { theme_.immersive = on; }
    void setWindowPrefsForTest(std::string title, bool reveal, std::array<std::string, 4> corners) {
        theme_.titleDoubleClick = std::move(title);
        theme_.revealDesktopOnClick = reveal;
        theme_.hotCorners = std::move(corners);
    }
    void setIslandEnabledForTest(bool on) { theme_.island.enabled = on; }
    IslandTheme& islandForTest() { return theme_.island; } // самопроверка: только в памяти
    void setMenuBarControlsForTest(std::vector<std::string> list) { theme_.menuBar.controls = std::move(list); }
    void setMenuBarControlModeForTest(const std::string& key, std::string mode) { theme_.menuBar.controlModes[key] = std::move(mode); }
    // Самопроверка «Джинна»: эффект включён и окно сворачивается в Dock (или в значок программы), что бы ни стояло в
    // настройках (только в памяти)
    void setMinimizeForTest(bool intoAppIcon = false) {
        motion_.dock.genie.enabled = true;
        theme_.dock.minimizeIntoAppIcon = intoAppIcon;
    }
    // Пиксели на pt для монитора: масштаб Windows × uiScale
    float scaleFor(float dpiScale) const { return dpiScale * (forcedUiScale_ > 0 ? forcedUiScale_ : theme_.uiScale); }
    // Масштаб поверх настроек (--ui-scale: проверка 125/150 % на мониторе 100 %), не пишется в user.json
    void forceUiScale(float s) { forcedUiScale_ = s; }
    const GlassStyle& glass() const { return isDark() ? theme_.glassDark : theme_.glassLight; }
    const Palette& palette() const { return isDark() ? theme_.dark : theme_.light; }
    // Цвета содержимого на подстраивающемся стекле: lightContent — светлое (над тёмным стеклом)
    VibrantColors vibrant(bool lightContent) const {
        VibrantColors v = lightContent ? theme_.vibrantLight : theme_.vibrantDark;
        if (isDark()) v.track = v.trackDark;
        return v;
    }
    const GlassStyle& menuGlass() const { return isDark() ? theme_.menuGlassDark : theme_.menuGlassLight; }
    const GlassStyle& spotlightGlass() const { return isDark() ? theme_.spotlightGlassDark : theme_.spotlightGlassLight; }
    const GlassStyle& controlGlass() const { return isDark() ? theme_.controlGlassDark : theme_.controlGlassLight; }
    const GlassStyle& windowGlass() const { return isDark() ? theme_.windowGlassDark : theme_.windowGlassLight; }
    const GlassStyle& windowSidebarGlass() const { return isDark() ? theme_.windowSidebarGlassDark : theme_.windowSidebarGlassLight; }
    const GlassStyle& galleryTileGlass() const { return isDark() ? theme_.galleryTileGlassDark : theme_.galleryTileGlassLight; }
    const GlassStyle& editSlotGlass() const { return isDark() ? theme_.editSlotGlassDark : theme_.editSlotGlassLight; }
    const GlassStyle& editBadgeGlass() const { return isDark() ? theme_.editBadgeGlassDark : theme_.editBadgeGlassLight; }
    const GlassStyle& switcherGlass() const { return isDark() ? theme_.switcherGlassDark : theme_.switcherGlassLight; }
    const GlassStyle& islandGlass() const { return theme_.islandGlass; }
    const GlassStyle& prefsColumnGlass(bool active = true) const {
        if (!active) return isDark() ? theme_.prefsColumnGlassDarkInactive : theme_.prefsColumnGlassLightInactive;
        return isDark() ? theme_.prefsColumnGlassDark : theme_.prefsColumnGlassLight;
    }
    const GlassStyle& prefsSidebarGlass(bool active = true) const {
        if (!active) return isDark() ? theme_.prefsSidebarGlassDarkInactive : theme_.prefsSidebarGlassLightInactive;
        return isDark() ? theme_.prefsSidebarGlassDark : theme_.prefsSidebarGlassLight;
    }
    const GlassStyle& prefsWindowGlass() const { return isDark() ? theme_.prefsWindowGlassDark : theme_.prefsWindowGlassLight; }
    const PrefsColors& prefsColors() const { return isDark() ? theme_.prefs.dark : theme_.prefs.light; }
    const FrameColors& frameColors() const { return isDark() ? theme_.frame.dark : theme_.frame.light; }

private:
    std::wstring dir_;
    Theme theme_;
    Motion motion_;
    bool dark_ = true;
    std::string forcedAppearance_; // --appearance: light | dark поверх настроек
    std::string forcedAccent_;     // --accent: ключ акцента поверх настроек
    std::string forcedIconAppearance_; // --icon-style: default | dark | clear | tinted поверх настроек
    float forcedUiScale_ = 0;      // --ui-scale: масштаб поверх настроек (0 — нет)
    Json user_;
    bool ignoreUser_ = false;
    bool userBroken_ = false; // user.json есть, но не разобрался: перед первой записью уходит в user.json.broken (setUser)
    // Время записи и размер user.json, каким его последний раз читали или писали (load, setUser): другие — файл переписал
    // другой процесс, setUser сначала перечитывает его
    std::pair<ULONGLONG, ULONGLONG> userStamp_{0, 0};
    Json setupTheme_, setupMotion_;
    Json finderTheme_, finderMotion_;
};

std::string readFileUtf8(const std::wstring& path, bool* ok = nullptr);
// Поля стекла из JSON поверх имеющихся (как в theme.json → glass)
void applyGlassJson(const Json& j, GlassStyle& g);
bool writeFileUtf8(const std::wstring& path, const std::string& data);

} // namespace tahoe
