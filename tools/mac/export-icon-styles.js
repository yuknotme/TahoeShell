// Стили значков Apple для TahoeShell: «Темное», «Прозрачное», «Однотонное» (Системные настройки → Оформление →
// Оформление значков и виджетов). Первая выгрузка (export-icons.js) брала значки через NSWorkspace, а он всегда отдаёт
// стиль «По умолчанию» — все четыре стиля совпали. Здесь значки рисует сама IconServices (на ней работают Dock и
// Finder) с нужным оформлением, сразу все стили — переключать настройки не нужно. IconServices — закрытый API, поэтому
// скрипт сначала смотрит, как она устроена в этой версии macOS (отчёт — probe/report.txt, пробные картинки —
// probe/samples), и только потом выгружает. Каждый шаг идёт отдельным процессом: сбой одного не роняет остальные.
// Ничего в системе не меняет: только читает значки и пишет папку в домашнюю.
//
// Запуск в Терминале (Программы → Утилиты → Терминал):
//     osascript -l JavaScript ~/Downloads/export-icon-styles.js
// Результат — ~/TahoeIconStyles.zip (откроется в Finder). Обычно 5–15 минут.
// Сообщения в Терминале — по-английски (ASCII): так их не испортит кодировка.
ObjC.import('AppKit');

const app = Application.currentApplication();
app.includeStandardAdditions = true;
const fm = $.NSFileManager.defaultManager;
const HOME = ObjC.unwrap($.NSHomeDirectory());
const OUT = HOME + '/TahoeIconStyles';
const PROBE = OUT + '/probe';
// Те же размеры, что у export-icons.js
const SETTINGS_SIZES = [16, 20, 22, 24, 27, 32, 40, 44, 48, 52, 54, 64, 104, 128, 256];
const APP_SIZES = [16, 20, 22, 32, 48, 64, 96, 128, 256, 512];
// Акценты macOS (Многоцветный … Графит) — для пробы цвета папок и «Однотонного»
const TINTS = {blue: [0.0, 0.478, 1.0], purple: [0.584, 0.239, 0.588], pink: [0.969, 0.31, 0.62], red: [0.878, 0.22, 0.243],
               orange: [0.969, 0.51, 0.106], yellow: [1.0, 0.776, 0.0], green: [0.384, 0.729, 0.275], graphite: [0.596, 0.596, 0.596]};

function note(s) {
    console.log(s);
}
function sh(cmd) {
    try {
        return app.doShellScript(cmd, {alteringLineEndings: false});
    } catch (e) {
        return '';
    }
}
function q(s) {
    return "'" + String(s).replace(/'/g, "'\\''") + "'";
}
function mkdir(p) {
    sh('/bin/mkdir -p ' + q(p));
}
function list(dir) {
    const a = fm.contentsOfDirectoryAtPathError($(dir), null);
    if (!a || a.isNil()) return [];
    return ObjC.deepUnwrap(a) || [];
}
function exists(p) {
    return fm.fileExistsAtPath($(p));
}
function writeText(p, s) {
    $(String(s)).writeToFileAtomicallyEncodingError($(p), true, $.NSUTF8StringEncoding, null);
}
function readText(p) {
    const s = $.NSString.stringWithContentsOfFileEncodingError($(p), $.NSUTF8StringEncoding, null);
    return s && !s.isNil() ? ObjC.unwrap(s) : '';
}
function safe(s) {
    return String(s).replace(/[\/\\:*?"<>|=,]/g, '_');
}
function str(x) {
    try {
        const u = ObjC.unwrap(x);
        return u === undefined ? String(x) : String(u);
    } catch (e) {
        return String(x);
    }
}
function className(o) {
    try {
        return str($.NSStringFromClass(o.class));
    } catch (e) {
        return '?';
    }
}

const sRGB = $.NSColorSpace.sRGBColorSpace;

// Картинка → PNG ровно w×h пикселей, sRGB, с прозрачностью (как в export-icons.js)
function png(img, w, h, path) {
    let rep = $.NSBitmapImageRep.alloc.initWithBitmapDataPlanesPixelsWidePixelsHighBitsPerSampleSamplesPerPixelHasAlphaIsPlanarColorSpaceNameBytesPerRowBitsPerPixel(
        null, w, h, 8, 4, true, false, $.NSCalibratedRGBColorSpace, 0, 0);
    try {
        const tagged = rep.bitmapImageRepByRetaggingWithColorSpace(sRGB);
        if (tagged && !tagged.isNil()) rep = tagged;
    } catch (e) {}
    const ctx = $.NSGraphicsContext.graphicsContextWithBitmapImageRep(rep);
    $.NSGraphicsContext.saveGraphicsState;
    $.NSGraphicsContext.setCurrentContext(ctx);
    try {
        ctx.setImageInterpolation(3);
    } catch (e) {}
    try {
        img.drawInRectFromRectOperationFraction($.NSMakeRect(0, 0, w, h), $.NSZeroRect, 2, 1.0);
    } finally {
        $.NSGraphicsContext.restoreGraphicsState;
    }
    const data = rep.representationUsingTypeProperties(4, $({}));
    data.writeToFileAtomically($(path), true);
}
function md5(path) {
    return sh('/sbin/md5 -q ' + q(path)).trim();
}

// ───────────── IconServices ─────────────

let IS = null;
function loadIS() {
    if (IS) return IS;
    IS = {};
    try {
        $.NSBundle.bundleWithPath($('/System/Library/PrivateFrameworks/IconServices.framework')).load;
    } catch (e) {}
    ['ISIcon', 'ISImageDescriptor', 'ISImage', 'ISBundleIcon', 'ISTypeIcon', 'ISGenericIcon', 'ISCompositeIcon', 'ISGraphicIcon',
     'ISGraphicSymbolIcon', 'ISGraphicIconConfiguration', 'ISIconManager', 'ISImageBag', 'NSISIconImageRep', 'ISCustomIcon',
     'ISConcreteIcon', 'ISIconFactory', 'ISSymbol', 'ISColor', 'ISTintColor', 'ISAppearance', 'ISIconAppearance',
     'ISImageAppearance', 'ISRenderingOptions', 'ISIconRenderer', 'ISIconStyle', 'ISStyle'].forEach(function (n) {
        try {
            const c = $.NSClassFromString($(n));
            if (c && !c.isNil()) IS[n] = c;
        } catch (e) {}
    });
    return IS;
}

function responds(cls, sel) {
    try {
        return !!cls.instancesRespondToSelector(sel);
    } catch (e) {
        return false;
    }
}
function classResponds(cls, sel) {
    try {
        return !!cls.respondsToSelector(sel);
    } catch (e) {
        return false;
    }
}
// Типы метода: «возврат(аргументы)» в кодировке ObjC (q — целое, d — double, @ — объект, ^{CGColor=} — CGColorRef)
function sigOf(cls, sel, isClass) {
    try {
        const s = isClass ? cls.methodSignatureForSelector(sel) : cls.instanceMethodSignatureForSelector(sel);
        if (!s || s.isNil()) return '';
        const args = [];
        for (let i = 2; i < s.numberOfArguments; ++i) args.push(str(s.getArgumentTypeAtIndex(i)));
        return str(s.methodReturnType) + '(' + args.join(',') + ')';
    } catch (e) {
        return '?';
    }
}

// Свойства ImageDescriptor, которые ищем (геттер; сеттер — set<Имя>:)
const DESC_KEYS = ['size', 'scale', 'shape', 'appearance', 'appearanceVariant', 'variant', 'variantOptions', 'iconAppearance',
    'iconAppearanceVariant', 'iconStyle', 'style', 'styleVariant', 'renderingMode', 'renderingStyle', 'colorScheme',
    'userInterfaceStyle', 'interfaceStyle', 'theme', 'iconTheme', 'tintColor', 'tint', 'tintStyle', 'tinted', 'glass',
    'glassStyle', 'clear', 'materialStyle', 'material', 'treatment', 'luminance', 'contrast', 'increasedContrast', 'vibrancy',
    'monochrome', 'templateStyle', 'specialIconOptions', 'darkMode', 'dark', 'appearanceName', 'appearanceStyle', 'layerStyle',
    'effectStyle', 'specularHighlights', 'drawBorder', 'shouldApplyMask', 'drawBadge', 'ignoreCache', 'preferredRenderingMode',
    'platform', 'idiom', 'symbolColor', 'enclosureColor', 'backgroundStyle', 'foregroundStyle', 'colorTreatment', 'accentColor',
    'fillStyle', 'appearances', 'decorations', 'options', 'flags', 'variantFlags', 'iconVariant', 'appearanceMode', 'mode',
    'colorMode', 'glassMode', 'renderMode', 'presentationStyle', 'iconPresentation', 'tintMode', 'lightingMode', 'isTinted',
    'isClear', 'isDark', 'wantsTinting', 'tintingMode', 'tintType', 'imageStyle', 'iconShape', 'shapeVariant'];
const ICON_SELS = ['initWithBundleIdentifier:', 'initWithURL:', 'initWithBundleURL:', 'initWithType:', 'initWithFileExtension:',
    'initWithResourceProxy:', 'initWithCustomIconURL:', 'imageForImageDescriptor:', 'imageForDescriptor:',
    'prepareImagesForImageDescriptors:', 'CGImageForImageDescriptor:', 'getImageForImageDescriptor:completion:',
    'getCGImageForImageDescriptor:completion:', 'imageForSize:scale:', 'imageForSize:scale:appearance:', 'bundleIdentifier', 'type',
    'url', 'URL', 'decorations', 'iconWithDecorations:', 'appearance', 'appearanceVariant'];
const IMAGE_SELS = ['CGImage', 'cgImage', 'placeholder', 'isPlaceholder', 'size', 'scale', 'bitmapData', 'image', 'imageRef'];
const REP_KEYS = ['icon', '_icon', 'isIcon', '_isIcon', 'iconObject', 'descriptor', '_descriptor', 'imageDescriptor',
    '_imageDescriptor', 'appearance', '_appearance'];
const DESC_CLASS_SELS = ['imageDescriptorNamed:', 'imageDescriptorWithSize:scale:', 'descriptorWithSize:scale:',
    'defaultAppearance', 'currentAppearance', 'systemAppearance', 'defaultAppearanceVariant', 'currentAppearanceVariant',
    'defaultTintColor', 'currentTintColor', 'iconAppearance', 'currentIconAppearance', 'systemIconAppearance'];

// ISIcon значка файла/пакета: из NSWorkspace (его NSISIconImageRep хранит ISIcon), иначе по id пакета
function iconForPath(path, bundleId) {
    loadIS();
    try {
        const img = $.NSWorkspace.sharedWorkspace.iconForFile($(path));
        const reps = img.representations;
        for (let i = 0; i < reps.count; ++i) {
            const r = reps.objectAtIndex(i);
            for (let k = 0; k < 4; ++k) {
                try {
                    const ic = r.valueForKey($(REP_KEYS[k]));
                    if (ic && !ic.isNil() && (ic.respondsToSelector('imageForImageDescriptor:') || ic.respondsToSelector('imageForDescriptor:'))) return ic;
                } catch (e) {}
            }
        }
    } catch (e) {}
    try {
        if (bundleId && IS.ISIcon && responds(IS.ISIcon, 'initWithBundleIdentifier:')) {
            const ic = IS.ISIcon.alloc.initWithBundleIdentifier($(bundleId));
            if (ic && !ic.isNil()) return ic;
        }
    } catch (e) {}
    try {
        if (IS.ISIcon && responds(IS.ISIcon, 'initWithURL:')) {
            const ic = IS.ISIcon.alloc.initWithURL($.NSURL.fileURLWithPath($(path)));
            if (ic && !ic.isNil()) return ic;
        }
    } catch (e) {}
    return null;
}

let TINT_TYPE = null; // тип аргумента setTintColor:
function tintObject(rgb) {
    const c = $.NSColor.colorWithSRGBRedGreenBlueAlpha(rgb[0], rgb[1], rgb[2], 1);
    if (TINT_TYPE === null) TINT_TYPE = IS.ISImageDescriptor ? sigOf(IS.ISImageDescriptor, 'setTintColor:') : '';
    if (TINT_TYPE.indexOf('CGColor') >= 0) return c.CGColor;
    return c;
}

// Описание картинки: размер px (масштаб 1) и свойства {ключ: число}; «__tint» — цвет [r, g, b]
function makeDesc(px, props) {
    const d = IS.ISImageDescriptor.alloc.initWithSizeScale($.NSMakeSize(px, px), 1);
    Object.keys(props || {}).forEach(function (k) {
        if (k === '__tint') d.setTintColor(tintObject(props[k]));
        else d.setValueForKey($(props[k]), $(k));
    });
    return d;
}

// Значок в описании → NSImage (или null); «заглушки» (ещё не готовые картинки) тоже null
function renderIcon(icon, px, props) {
    const d = makeDesc(px, props);
    try {
        if (icon.respondsToSelector('prepareImagesForImageDescriptors:')) icon.prepareImagesForImageDescriptors($([d]));
    } catch (e) {}
    let im = null;
    if (icon.respondsToSelector('imageForImageDescriptor:')) im = icon.imageForImageDescriptor(d);
    else if (icon.respondsToSelector('imageForDescriptor:')) im = icon.imageForDescriptor(d);
    if (!im || im.isNil()) return null;
    let cg = null;
    if (im.respondsToSelector('CGImage')) cg = im.CGImage;
    else if (im.respondsToSelector('cgImage')) cg = im.cgImage;
    if (!cg) return null;
    return $.NSImage.alloc.initWithCGImageSize(cg, $.NSMakeSize(px, px));
}

// ───────────── Проба ─────────────

const SAMPLES = [
    ['Safari', '/Applications/Safari.app', 'com.apple.Safari'],
    ['Weather', '/System/Applications/Weather.app', 'com.apple.weather'],
    ['Finder', '/System/Library/CoreServices/Finder.app', 'com.apple.finder'],
    ['Folder', HOME + '/Library', ''],
    ['Downloads', HOME + '/Downloads', ''],
    ['Keyboard', '/System/Library/ExtensionKit/Extensions/KeyboardSettings.appex', 'com.apple.Keyboard-Settings.extension'],
    ['WiFi', '/System/Library/ExtensionKit/Extensions/Wi-Fi.appex', ''],
    ['Trash', HOME + '/.Trash', ''],
];

function probeMain() {
    const rep = [];
    const out = {ok: false, keys: {}, single: {}, combos: [], tintType: ''};
    const flush = function () {
        writeText(PROBE + '/report.txt', rep.join('\n'));
        writeText(PROBE + '/probe.json', JSON.stringify(out, null, 1));
    };
    const S = PROBE + '/samples';
    mkdir(S);
    rep.push('macOS: ' + sh('/usr/bin/sw_vers').replace(/\n/g, ' ') + ' | ' + sh('/usr/bin/uname -m').trim());
    rep.push('defaults -g (icon/tint/appearance):\n' + sh("/usr/bin/defaults read -g 2>/dev/null | /usr/bin/grep -i -E 'icon|tint|appearance|folder|glass|accent|highlight'"));
    rep.push('defaults -currentHost -g:\n' + sh("/usr/bin/defaults -currentHost read -g 2>/dev/null | /usr/bin/grep -i -E 'icon|tint|appearance|folder|glass'"));
    rep.push('defaults com.apple.dock (icon/tint):\n' + sh("/usr/bin/defaults read com.apple.dock 2>/dev/null | /usr/bin/grep -i -E 'icon|tint|appearance|style'"));
    rep.push('defaults com.apple.iconservices:\n' + sh('/usr/bin/defaults read com.apple.iconservices 2>/dev/null | /usr/bin/head -50'));
    flush();

    loadIS();
    rep.push('classes: ' + Object.keys(IS).join(', '));
    flush();
    const D = IS.ISImageDescriptor;
    if (!D || !IS.ISIcon) {
        rep.push('NO IconServices classes');
        flush();
        return 'no classes';
    }
    // Методы и свойства
    const keyInfo = {};
    DESC_KEYS.forEach(function (k) {
        const setter = 'set' + k.charAt(0).toUpperCase() + k.slice(1) + ':';
        const g = responds(D, k), s = responds(D, setter);
        if (g || s) keyInfo[k] = {get: g ? sigOf(D, k) : '', set: s ? sigOf(D, setter) : ''};
    });
    out.keys = keyInfo;
    rep.push('ISImageDescriptor keys: ' + JSON.stringify(keyInfo));
    rep.push('ISImageDescriptor class methods: ' + DESC_CLASS_SELS.filter(function (s) {
        return classResponds(D, s);
    }).map(function (s) {
        return s + ' ' + sigOf(D, s, true);
    }).join('; '));
    rep.push('ISImageDescriptor init: ' + ['initWithSize:scale:', 'init', 'initWithSize:scale:appearance:', 'initWithSize:scale:appearance:appearanceVariant:'].filter(function (s) {
        return responds(D, s);
    }).map(function (s) {
        return s + ' ' + sigOf(D, s);
    }).join('; '));
    rep.push('ISIcon: ' + ICON_SELS.filter(function (s) {
        return responds(IS.ISIcon, s);
    }).map(function (s) {
        return s + ' ' + sigOf(IS.ISIcon, s);
    }).join('; '));
    if (IS.ISImage) rep.push('ISImage: ' + IMAGE_SELS.filter(function (s) {
        return responds(IS.ISImage, s);
    }).map(function (s) {
        return s + ' ' + sigOf(IS.ISImage, s);
    }).join('; '));
    flush();

    // Что внутри картинки NSWorkspace
    try {
        const img = $.NSWorkspace.sharedWorkspace.iconForFile($('/Applications/Safari.app'));
        const reps = img.representations;
        rep.push('NSWorkspace Safari reps: ' + reps.count);
        for (let i = 0; i < reps.count && i < 3; ++i) {
            const r = reps.objectAtIndex(i);
            rep.push('  rep ' + i + ': ' + className(r) + ' ' + str(r.description).slice(0, 400));
            REP_KEYS.forEach(function (k) {
                try {
                    const v = r.valueForKey($(k));
                    if (v && !v.isNil()) rep.push('    ' + k + ' = ' + className(v) + ' ' + str(v.description).slice(0, 600));
                } catch (e) {}
            });
        }
    } catch (e) {
        rep.push('reps: ' + e);
    }
    flush();

    // Значки проб
    const icons = {};
    SAMPLES.forEach(function (s) {
        const ic = iconForPath(s[1], s[2]);
        icons[s[0]] = ic;
        rep.push('icon ' + s[0] + ': ' + (ic ? className(ic) + ' ' + str(ic.description).slice(0, 300) : 'none'));
    });
    flush();
    // Описание по умолчанию: что в нём
    try {
        const d0 = makeDesc(64, {});
        rep.push('descriptor: ' + str(d0.description).slice(0, 1500));
        Object.keys(keyInfo).forEach(function (k) {
            try {
                rep.push('  ' + k + ' = ' + str(d0.valueForKey($(k))));
            } catch (e) {}
        });
        try {
            const data = $.NSKeyedArchiver.archivedDataWithRootObjectRequiringSecureCodingError(d0, false, null);
            if (data && !data.isNil()) {
                data.writeToFileAtomically($(PROBE + '/descriptor.plist'), true);
                rep.push('descriptor archive: ' + sh('/usr/bin/plutil -p ' + q(PROBE + '/descriptor.plist') + ' 2>&1 | /usr/bin/head -80'));
            }
        } catch (e) {
            rep.push('archive: ' + e);
        }
    } catch (e) {
        rep.push('makeDesc failed: ' + e);
        flush();
        return 'makeDesc failed';
    }
    flush();

    // Пробные картинки: как есть, NSWorkspace в светлом и тёмном, IconServices без свойств
    const LIGHT = $.NSAppearance.appearanceNamed($('NSAppearanceNameAqua'));
    const DARK = $.NSAppearance.appearanceNamed($('NSAppearanceNameDarkAqua'));
    ['Safari', 'Weather', 'Folder'].forEach(function (n) {
        const path = SAMPLES.filter(function (s) {
            return s[0] === n;
        })[0][1];
        [['ws-light', LIGHT], ['ws-dark', DARK]].forEach(function (a) {
            try {
                const was = $.NSAppearance.currentAppearance;
                $.NSAppearance.setCurrentAppearance(a[1]);
                png($.NSWorkspace.sharedWorkspace.iconForFile($(path)), 128, 128, S + '/' + a[0] + '-' + n + '.png');
                $.NSAppearance.setCurrentAppearance(was);
            } catch (e) {
                rep.push(a[0] + ' ' + n + ': ' + e);
            }
        });
    });
    try {
        $.NSApplication.sharedApplication;
        png($.NSWorkspace.sharedWorkspace.iconForFile($('/Applications/Safari.app')), 128, 128, S + '/ws-nsapp-Safari.png');
    } catch (e) {
        rep.push('nsapp: ' + e);
    }
    const hashOf = function (name, props, px) {
        const ic = icons[name];
        if (!ic) return 'none';
        try {
            const im = renderIcon(ic, px || 128, props);
            if (!im) return 'null';
            const file = S + '/' + safe(Object.keys(props).map(function (k) {
                return k + '-' + props[k];
            }).join('_') || 'base') + '-' + name + '.png';
            png(im, px || 128, px || 128, file);
            return md5(file);
        } catch (e) {
            return 'err ' + e;
        }
    };
    const base = {};
    ['Safari', 'Weather', 'Folder', 'Keyboard'].forEach(function (n) {
        base[n] = hashOf(n, {});
    });
    rep.push('base hashes: ' + JSON.stringify(base));
    rep.push('ws hashes: ' + ['ws-light-Safari', 'ws-dark-Safari', 'ws-nsapp-Safari', 'ws-light-Folder', 'ws-dark-Folder'].map(function (f) {
        return f + '=' + md5(S + '/' + f + '.png');
    }).join(' '));
    flush();
    if (base.Safari.length !== 32) {
        rep.push('IconServices render failed for Safari: ' + base.Safari);
        flush();
        return 'render failed';
    }

    // Каждое целое свойство по отдельности: значения 0…5 — какие меняют картинку
    const ints = /^[qQiIlLsScCB]/;
    const relevant = /appear|variant|style|theme|tint|glass|clear|treat|lumin|contrast|vibran|mono|dark|render|scheme|material|effect|specular|mode|flag|option|shape/i;
    // Если тип аргумента не прочитался — только свойства с «перечислимыми» именами
    const enumNames = /^(appearance|appearanceVariant|variant|iconAppearance|iconAppearanceVariant|iconStyle|style|styleVariant|renderingMode|renderingStyle|colorScheme|userInterfaceStyle|interfaceStyle|theme|iconTheme|treatment|glassStyle|tintStyle|materialStyle|luminance|contrast|vibrancy|appearanceMode|mode|colorMode|glassMode|renderMode|tintMode|tintingMode|tintType|iconVariant|appearanceStyle|specialIconOptions|variantOptions)$/;
    const keysToTry = Object.keys(keyInfo).filter(function (k) {
        const set = keyInfo[k].set;
        if (!set || !relevant.test(k)) return false;
        const known = /^[a-zA-Z@^{v?]/.test(set) && set.indexOf('(') > 0 && set.indexOf('object') < 0;
        return known ? ints.test(set.slice(set.indexOf('(') + 1)) : enumNames.test(k);
    });
    rep.push('trying keys: ' + keysToTry.join(', '));
    flush();
    keysToTry.forEach(function (k) {
        const res = {};
        const maxV = /B\)$/.test(keyInfo[k].set) ? 1 : 5;
        for (let v = 0; v <= maxV; ++v) {
            const p = {};
            p[k] = v;
            res[v] = {Safari: hashOf('Safari', p), Weather: hashOf('Weather', p), Folder: hashOf('Folder', p)};
        }
        out.single[k] = res;
        rep.push('key ' + k + ': ' + JSON.stringify(res));
        flush();
    });
    // Цвет оттенка: есть ли и меняет ли что-нибудь
    if (keyInfo.tintColor && keyInfo.tintColor.set) {
        out.tintType = sigOf(D, 'setTintColor:');
        rep.push('tintColor type: ' + out.tintType);
        ['orange', 'green'].forEach(function (c) {
            const p = {__tint: TINTS[c]};
            rep.push('tint ' + c + ': Safari ' + hashOf('Safari', p) + ' Folder ' + hashOf('Folder', p));
        });
        flush();
    }

    // Сочетания: до трёх свойств, которые что-то меняют, со всеми их «разными» значениями
    const sig = function (h) {
        return h.Safari + h.Weather + h.Folder;
    };
    const baseSig = base.Safari + base.Weather + base.Folder;
    const useful = keysToTry.map(function (k) {
        const vals = [];
        const seen = {};
        seen[baseSig] = 1;
        Object.keys(out.single[k]).forEach(function (v) {
            const s = sig(out.single[k][v]);
            if (s.indexOf('err') >= 0 || s.indexOf('null') >= 0 || seen[s]) return;
            seen[s] = 1;
            vals.push(+v);
        });
        return {k: k, vals: vals};
    }).filter(function (u) {
        return u.vals.length;
    }).sort(function (a, b) {
        return b.vals.length - a.vals.length;
    }).slice(0, 3);
    rep.push('useful: ' + JSON.stringify(useful));
    // null — свойство не трогаем (как в описании по умолчанию)
    let combos = [{}];
    useful.forEach(function (u) {
        const next = [];
        combos.forEach(function (c) {
            [null].concat(u.vals).forEach(function (v) {
                const n = JSON.parse(JSON.stringify(c));
                if (v !== null) n[u.k] = v;
                next.push(n);
            });
        });
        combos = next;
    });
    const seen = {};
    seen[baseSig] = 1;
    combos.slice(0, 40).forEach(function (c) {
        if (!Object.keys(c).length) return;
        const h = {Safari: hashOf('Safari', c), Weather: hashOf('Weather', c), Folder: hashOf('Folder', c)};
        hashOf('Keyboard', c);
        hashOf('Finder', c);
        const s = sig(h);
        if (seen[s] || s.indexOf('err') >= 0 || s.indexOf('null') >= 0) return;
        seen[s] = 1;
        out.combos.push(c);
    });
    rep.push('combos: ' + JSON.stringify(out.combos));
    out.ok = out.combos.length > 0;
    flush();
    return 'probe ok, combos ' + out.combos.length;
}

// ───────────── Выгрузка одного стиля ─────────────

function info(path) {
    const e = {};
    try {
        e.display = ObjC.unwrap(fm.displayNameAtPath($(path)));
    } catch (x) {}
    try {
        const d = $.NSDictionary.dictionaryWithContentsOfFile($(path + '/Contents/Info.plist'));
        if (d && !d.isNil()) {
            const v = function (k) {
                const o = d.objectForKey($(k));
                return o && !o.isNil() ? ObjC.unwrap(o) : undefined;
            };
            e.id = v('CFBundleIdentifier');
            e.name = v('CFBundleName');
            e.displayName = v('CFBundleDisplayName');
            e.exe = v('CFBundleExecutable');
        }
    } catch (x) {}
    return e;
}
function apps(dir) {
    return list(dir).filter(function (n) {
        return /\.app$/.test(n);
    }).map(function (n) {
        return dir + '/' + n;
    });
}

function exportMain(name, props) {
    loadIS();
    const S = OUT + '/' + name;
    sh('rm -rf ' + q(S));
    mkdir(S);
    let images = 0, failed = 0;
    const log = [];
    const one = function (path, id, dir, sizes) {
        mkdir(dir);
        const ic = iconForPath(path, id);
        if (!ic) {
            ++failed;
            log.push('no icon: ' + path);
            return;
        }
        sizes.forEach(function (s) {
            try {
                const im = renderIcon(ic, s, props);
                if (!im) {
                    ++failed;
                    return;
                }
                png(im, s, s, dir + '/icon@' + s + '.png');
                ++images;
            } catch (e) {
                ++failed;
                log.push('render ' + path + ' @' + s + ': ' + e);
            }
        });
    };
    const index = {style: name, props: props, settings: [], apps: []};
    const settings = [];
    list('/System/Library/ExtensionKit/Extensions').forEach(function (n) {
        if (/\.appex$/.test(n)) settings.push(['ext', '/System/Library/ExtensionKit/Extensions/' + n]);
    });
    list('/System/Library/PreferencePanes').forEach(function (n) {
        if (/\.prefPane$/.test(n)) settings.push(['panes', '/System/Library/PreferencePanes/' + n]);
    });
    ['/System/Applications/System Settings.app', '/System/Library/CoreServices/ControlCenter.app', '/System/Library/CoreServices/Dock.app',
     '/System/Library/CoreServices/CoreTypes.bundle'].forEach(function (p) {
        if (exists(p)) settings.push(['app', p]);
    });
    settings.forEach(function (s, i) {
        const f = safe(s[1].split('/').pop());
        const e = info(s[1]);
        one(s[1], e.id, S + '/settings/' + f, SETTINGS_SIZES);
        index.settings.push({path: s[1], display: e.display, id: e.id, name: e.name, displayName: e.displayName, exe: e.exe, group: s[0], folder: f});
        if (i % 50 === 49) note('  ' + name + ': settings ' + (i + 1) + ' / ' + settings.length);
    });
    let all = [];
    ['/Applications', '/Applications/Utilities', '/System/Applications', '/System/Applications/Utilities', '/System/Library/CoreServices',
     '/System/Library/CoreServices/Applications', HOME + '/Applications'].forEach(function (d) {
        all = all.concat(apps(d));
    });
    all.forEach(function (p, i) {
        const f = safe(p.split('/').pop());
        const e = info(p);
        one(p, e.id, S + '/apps/' + f, APP_SIZES);
        index.apps.push({path: p, display: e.display, id: e.id, name: e.name, displayName: e.displayName, exe: e.exe, folder: f});
        if (i % 50 === 49) note('  ' + name + ': apps ' + (i + 1) + ' / ' + all.length);
    });
    const folders = {folder: HOME + '/Library', downloads: HOME + '/Downloads', documents: HOME + '/Documents', desktop: HOME + '/Desktop',
                     home: HOME, applications: '/Applications', trash: HOME + '/.Trash'};
    Object.keys(folders).forEach(function (k) {
        if (exists(folders[k])) one(folders[k], '', S + '/folders/' + k, APP_SIZES);
    });
    writeText(OUT + '/index-' + name + '.json', JSON.stringify(index, null, 1));
    writeText(OUT + '/log-' + name + '.txt', log.join('\n'));
    return name + ': images ' + images + ', failed ' + failed;
}

// ───────────── Главный процесс ─────────────

function selfPath() {
    const a = ObjC.deepUnwrap($.NSProcessInfo.processInfo.arguments) || [];
    for (let i = a.length - 1; i >= 0; --i)
        if (/\.(js|scpt)$/i.test(a[i])) return a[i];
    return '';
}

function run(argv) {
    if (argv && argv.length && String(argv[0]) === 'probe') return probeMain();
    if (argv && argv.length >= 3 && String(argv[0]) === 'export') return exportMain(String(argv[1]), JSON.parse(String(argv[2])));

    const SELF = selfPath();
    if (!SELF) return 'Cannot find the script path. Run it as: osascript -l JavaScript ~/Downloads/export-icon-styles.js';
    sh('rm -rf ' + q(OUT) + ' ' + q(HOME + '/TahoeIconStyles.zip'));
    mkdir(PROBE);
    note('TahoeIconStyles: step 1/3 - looking at how this macOS draws icon styles (about a minute)...');
    const pr = sh('/usr/bin/osascript -l JavaScript ' + q(SELF) + ' probe > ' + q(PROBE + '/probe-out.txt') + ' 2>&1; echo $?').trim();
    let probe = {};
    try {
        probe = JSON.parse(readText(PROBE + '/probe.json'));
    } catch (e) {}
    const combos = probe.combos || [];
    note('  probe exit ' + pr + ', styles found: ' + combos.length);
    combos.forEach(function (c, i) {
        const name = 'S' + (i + 1) + '-' + Object.keys(c).map(function (k) {
            return k === '__tint' ? 'tint' : k + c[k];
        }).join('-');
        note('TahoeIconStyles: step 2/3 - style ' + (i + 1) + ' of ' + combos.length + ' (' + name + '), 1-3 minutes...');
        const r = sh('/usr/bin/osascript -l JavaScript ' + q(SELF) + ' export ' + q(name) + ' ' + q(JSON.stringify(c)) + ' 2>&1 | /usr/bin/tail -3');
        note('  ' + r.replace(/\n/g, ' | '));
    });
    note('TahoeIconStyles: step 3/3 - packing...');
    sh('cd ' + q(HOME) + ' && rm -f TahoeIconStyles.zip && /usr/bin/zip -qry TahoeIconStyles.zip TahoeIconStyles');
    sh('open -R ' + q(HOME + '/TahoeIconStyles.zip'));
    note('Done: ' + HOME + '/TahoeIconStyles.zip' + (combos.length ? '' : ' (styles were not found - the zip has a report for the developer)'));
    return 'OK';
}
