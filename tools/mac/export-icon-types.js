// Третья выгрузка значков Apple для TahoeShell. Две первые (export-icons.js, export-icon-styles.js) сняли значки программ,
// пакетов «Системных настроек» и стили «Темное» и «Прозрачное». Здесь — то, чего в них нет:
//   1) системные «типы» значков (com.apple.graphic-icon.*: «Основные», «Аккумулятор», «Таймер», строки «Универсального
//      доступа», «Конфиденциальности», «Хранилища», «Общего доступа»…) и значки пакетов, которые описаны так же (элементы
//      Пункта управления) — во всех стилях и во всех мелких размерах;
//   2) «Однотонное» — IconServices ждёт цвет оттенка своим объектом (обычный NSColor она не взяла), скрипт ищет какой;
//   3) обычная папка и цвета папок («Цвет папок»), значки программ в мелких размерах.
// Стили известны по прошлой пробе (TahoeIconStyles/probe/report.txt): «Темное» — appearance 1, «Прозрачное» —
// appearanceVariant 2 (и с appearance 1 — прозрачное тёмное). Ничего в системе не меняет: только читает значки.
//
// Запуск в Терминале (Программы → Утилиты → Терминал):
//     osascript -l JavaScript ~/Downloads/export-icon-types.js
// Результат — ~/TahoeIcons3.zip (откроется в Finder). Обычно 15–30 минут.
// Сообщения в Терминале — по-английски (ASCII): так их не испортит кодировка.
ObjC.import('AppKit');

const app = Application.currentApplication();
app.includeStandardAdditions = true;
const fm = $.NSFileManager.defaultManager;
const HOME = ObjC.unwrap($.NSHomeDirectory());
const OUT = HOME + '/TahoeIcons3';
// Размеры типов и пакетов Настроек: каждый пиксель 16…48 (у мелких значков поля сетки зависят от размера — нужен ровно
// свой холст), дальше выборочно
const TYPE_SIZES = (function () {
    const a = [];
    for (let s = 16; s <= 48; ++s) a.push(s);
    return a.concat([52, 54, 56, 60, 64, 72, 80, 96, 104, 128, 256]);
})();
// Программы: недостающие мелкие размеры (крупные уже выгружены); для «Однотонного» — все
const APP_SMALL = [18, 24, 26, 28, 30, 34, 36, 38, 40, 42, 44];
const APP_ALL = [16, 18, 20, 22, 24, 26, 28, 30, 32, 34, 36, 38, 40, 42, 44, 48, 64, 96, 128, 256, 512];
// Стили: свойства описания картинки IconServices
const STYLES = [
    ['Default', null],
    ['Dark', {appearance: 1}],
    ['Clear', {appearanceVariant: 2}],
    ['ClearDark', {appearanceVariant: 2, appearance: 1}],
];
// Акценты macOS (как кружки «Цвет» на Mac пользователя): для «Однотонного» и цвета папок
const COLORS = {blue: [0.063, 0.431, 0.973], purple: [0.549, 0.275, 0.549], pink: [0.969, 0.329, 0.584], red: [0.859, 0.208, 0.216],
                orange: [0.969, 0.475, 0.231], yellow: [0.996, 0.761, 0.231], green: [0.341, 0.698, 0.239], graphite: [0.557, 0.557, 0.557]};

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
function md5(path) {
    return sh('/sbin/md5 -q ' + q(path)).trim();
}
function plist(path) {
    try {
        const d = $.NSDictionary.dictionaryWithContentsOfFile($(path));
        return d && !d.isNil() ? ObjC.deepUnwrap(d) : null;
    } catch (e) {
        return null;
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

// ───────────── IconServices ─────────────

let IS = null;
function loadIS() {
    if (IS) return IS;
    IS = {};
    ['IconServices', 'IconFoundation'].forEach(function (f) {
        try {
            $.NSBundle.bundleWithPath($('/System/Library/PrivateFrameworks/' + f + '.framework')).load;
        } catch (e) {}
    });
    ['ISIcon', 'ISImageDescriptor', 'NSISIconImageRep', 'IFColor', 'ISColor', 'IFTintColor', 'ISTintColor', 'IFColorProvider'].forEach(function (n) {
        try {
            const c = $.NSClassFromString($(n));
            if (c && !c.isNil()) IS[n] = c;
        } catch (e) {}
    });
    return IS;
}

// ISIcon картинки NSWorkspace (её NSISIconImageRep хранит ISIcon)
function iconOfImage(img) {
    try {
        const reps = img.representations;
        for (let i = 0; i < reps.count; ++i) {
            const r = reps.objectAtIndex(i);
            for (const k of ['icon', '_icon']) {
                try {
                    const ic = r.valueForKey($(k));
                    if (ic && !ic.isNil() && (ic.respondsToSelector('imageForDescriptor:') || ic.respondsToSelector('imageForImageDescriptor:'))) return ic;
                } catch (e) {}
            }
        }
    } catch (e) {}
    return null;
}
function wsFile(path) {
    return $.NSWorkspace.sharedWorkspace.iconForFile($(path));
}
function wsType(uti) {
    try {
        const img = $.NSWorkspace.sharedWorkspace.iconForFileType($(uti));
        if (img && !img.isNil()) return img;
    } catch (e) {}
    return null;
}

// Цвет оттенка: объект, который примет IconServices (у него есть -digest). Ищется один раз (findTint)
let TINT = null; // {cls, ctor}
function makeTint(rgb) {
    if (!TINT) return null;
    const c = IS[TINT.cls];
    const ns = $.NSColor.colorWithSRGBRedGreenBlueAlpha(rgb[0], rgb[1], rgb[2], 1);
    switch (TINT.ctor) {
    case 'class rgba': return c.colorWithRedGreenBlueAlpha(rgb[0], rgb[1], rgb[2], 1);
    case 'init rgba': return c.alloc.initWithRedGreenBlueAlpha(rgb[0], rgb[1], rgb[2], 1);
    case 'init cg': return c.alloc.initWithCGColor(ns.CGColor);
    case 'class cg': return c.colorWithCGColor(ns.CGColor);
    case 'init color': return c.alloc.initWithColor(ns);
    case 'init nscolor': return c.alloc.initWithNSColor(ns);
    }
    return null;
}

// Описание картинки: размер px (масштаб 1) и свойства {ключ: число}; «__tint» — цвет [r, g, b]
function makeDesc(px, props) {
    const d = IS.ISImageDescriptor.alloc.initWithSizeScale($.NSMakeSize(px, px), 1);
    Object.keys(props || {}).forEach(function (k) {
        if (k === '__tint') {
            const t = makeTint(props[k]);
            if (t) d.setTintColor(t);
        } else {
            d.setValueForKey($(props[k]), $(k));
        }
    });
    return d;
}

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

// Значок (картинка NSWorkspace) во всех размерах: стиль «По умолчанию» — как его рисует сам NSWorkspace (так рисует
// Finder: с цветом папок), остальные — IconServices с описанием стиля
function exportImage(img, dir, sizes, props) {
    mkdir(dir);
    let n = 0;
    const icon = props ? iconOfImage(img) : null;
    if (props && !icon) return 0;
    sizes.forEach(function (s) {
        try {
            const im = props ? renderIcon(icon, s, props) : img;
            if (!im) return;
            png(im, s, s, dir + '/icon@' + s + '.png');
            ++n;
        } catch (e) {}
    });
    return n;
}

// ───────────── Что выгружать ─────────────

// Типы-значки: CoreTypes и все пакеты, где описаны ISGraphicIconConfiguration (Настройки, Пункт управления…)
function graphicTypes() {
    note('  searching system bundles for graphic icons (a minute or two)...');
    const files = sh("/usr/bin/find /System/Library /System/Applications /System/Cryptexes/App/System/Applications -name Info.plist -size -400k " +
                     "-print0 2>/dev/null | /usr/bin/xargs -0 /usr/bin/grep -l ISGraphicIconConfiguration 2>/dev/null").split(/[\r\n]+/).filter(Boolean);
    const core = '/System/Library/CoreServices/CoreTypes.bundle/Contents/Info.plist';
    if (files.indexOf(core) < 0) files.unshift(core);
    const types = {}, bundles = [];
    files.forEach(function (f) {
        const p = plist(f);
        if (!p) return;
        ['UTExportedTypeDeclarations', 'UTImportedTypeDeclarations'].forEach(function (k) {
            (p[k] || []).forEach(function (t) {
                const id = t.UTTypeIdentifier;
                if (!id) return;
                const icons = t.UTTypeIcons || {};
                const conf = [].concat(t.UTTypeConformsTo || []).join(' ');
                if (icons.ISGraphicIconConfiguration || /graphic-icon/.test(id + ' ' + conf))
                    types[id] = {id: id, owner: f, config: icons.ISGraphicIconConfiguration || null};
            });
        });
        // Пакет, у которого сам значок — графический (элементы Пункта управления, расширения): его значок
        const bi = p.CFBundleIcons || {};
        if (bi.ISGraphicIconConfiguration) {
            const path = f.replace(/\/Contents\/Info\.plist$/, '').replace(/\/Info\.plist$/, '');
            bundles.push({path: path, id: p.CFBundleIdentifier, name: p.CFBundleName, displayName: p.CFBundleDisplayName,
                          config: bi.ISGraphicIconConfiguration, folder: safe(path.split('/').pop())});
        }
    });
    return {types: Object.keys(types).sort().map(function (k) {
        return types[k];
    }), bundles: bundles, files: files.length};
}

// Пакеты «Системных настроек» (как в export-icons.js, но только разделы Настроек — они видны в TahoeShell)
function settingsBundles() {
    const out = [];
    list('/System/Library/ExtensionKit/Extensions').forEach(function (n) {
        if (!/\.appex$/.test(n)) return;
        const path = '/System/Library/ExtensionKit/Extensions/' + n;
        const p = plist(path + '/Contents/Info.plist') || {};
        const attrs = p.EXAppExtensionAttributes || p.NSExtension || {};
        const point = attrs.EXExtensionPointIdentifier || attrs.NSExtensionPointIdentifier || '';
        if (/Settings/.test(point)) out.push(path);
    });
    list('/System/Library/PreferencePanes').forEach(function (n) {
        if (/\.prefPane$/.test(n)) out.push('/System/Library/PreferencePanes/' + n);
    });
    return out;
}

function apps() {
    let all = [];
    ['/Applications', '/Applications/Utilities', '/System/Applications', '/System/Applications/Utilities', '/System/Library/CoreServices',
     '/System/Library/CoreServices/Applications', HOME + '/Applications'].forEach(function (d) {
        all = all.concat(list(d).filter(function (n) {
            return /\.app$/.test(n);
        }).map(function (n) {
            return d + '/' + n;
        }));
    });
    return all;
}

// ───────────── Шаги (каждый — отдельным процессом) ─────────────

// Шаг 1: каким объектом задать цвет оттенка и какой вариант — «Однотонное»
function tintMain() {
    loadIS();
    const P = OUT + '/probe';
    mkdir(P + '/samples');
    const rep = ['classes: ' + Object.keys(IS).join(', ')];
    const res = {ok: false};
    const weather = iconOfImage(wsFile('/System/Applications/Weather.app'));
    const folder = iconOfImage(wsType('public.folder'));
    const wifi = iconOfImage(wsFile('/System/Library/ExtensionKit/Extensions/Wi-Fi.appex'));
    const shot = function (icon, props, name) {
        try {
            const im = renderIcon(icon, 128, props);
            if (!im) return 'null';
            const f = P + '/samples/' + name + '.png';
            png(im, 128, 128, f);
            return md5(f);
        } catch (e) {
            return 'err ' + e;
        }
    };
    const ctors = [['class rgba', true, 'colorWithRed:green:blue:alpha:'], ['init rgba', false, 'initWithRed:green:blue:alpha:'],
                   ['init cg', false, 'initWithCGColor:'], ['class cg', true, 'colorWithCGColor:'], ['init color', false, 'initWithColor:'],
                   ['init nscolor', false, 'initWithNSColor:']];
    const found = [];
    ['IFColor', 'ISColor', 'IFTintColor', 'ISTintColor', 'IFColorProvider'].forEach(function (cls) {
        if (!IS[cls]) return;
        ctors.forEach(function (c) {
            let ok = false;
            try {
                ok = c[1] ? IS[cls].respondsToSelector(c[2]) : IS[cls].instancesRespondToSelector(c[2]);
            } catch (e) {}
            if (!ok) return;
            TINT = {cls: cls, ctor: c[0]};
            try {
                const t = makeTint(COLORS.orange);
                const good = t && !t.isNil() && t.respondsToSelector('digest');
                rep.push(cls + ' ' + c[0] + ': ' + (good ? 'ok ' + str(t.description).slice(0, 120) : 'no digest'));
                if (good) found.push({cls: cls, ctor: c[0]});
            } catch (e) {
                rep.push(cls + ' ' + c[0] + ': ' + e);
            }
        });
    });
    writeText(P + '/tint-report.txt', rep.join('\n'));
    // Какой вариант с цветом меняет картинку: 4 или 1, светлый и тёмный
    for (let i = 0; i < found.length && !res.ok; ++i) {
        TINT = found[i];
        const h = {};
        [4, 1, 3].forEach(function (v) {
            [0, 1].forEach(function (a) {
                const plain = shot(weather, {appearanceVariant: v, appearance: a}, 'weather-v' + v + 'a' + a);
                const tinted = shot(weather, {appearanceVariant: v, appearance: a, __tint: COLORS.orange}, 'weather-v' + v + 'a' + a + '-orange');
                h['v' + v + 'a' + a] = plain !== tinted && tinted.length === 32;
            });
        });
        rep.push('tint ' + JSON.stringify(TINT) + ': ' + JSON.stringify(h));
        const variant = h.v4a0 ? 4 : h.v1a0 ? 1 : h.v3a0 ? 3 : 0;
        if (variant) {
            res.ok = true;
            res.tint = TINT;
            res.variant = variant;
        }
    }
    // Однотонные пробы каждого цвета и цвет папок
    if (res.ok) {
        TINT = res.tint;
        Object.keys(COLORS).forEach(function (k) {
            shot(weather, {appearanceVariant: res.variant, __tint: COLORS[k]}, 'tinted-weather-' + k);
            shot(weather, {appearanceVariant: res.variant, appearance: 1, __tint: COLORS[k]}, 'tinted-dark-weather-' + k);
            shot(wifi, {appearanceVariant: res.variant, __tint: COLORS[k]}, 'tinted-wifi-' + k);
        });
        const plain = shot(folder, {}, 'folder-plain');
        const colored = shot(folder, {__tint: COLORS.orange}, 'folder-orange');
        res.folderTint = plain !== colored && colored.length === 32;
        if (res.folderTint)
            Object.keys(COLORS).forEach(function (k) {
                shot(folder, {__tint: COLORS[k]}, 'folder-' + k);
            });
    }
    rep.push('result: ' + JSON.stringify(res));
    writeText(P + '/tint-report.txt', rep.join('\n'));
    writeText(P + '/tint.json', JSON.stringify(res));
    return 'tint ' + (res.ok ? 'ok' : 'not found');
}

// Шаг 2: один стиль — типы, графические пакеты, пакеты Настроек (все мелкие размеры), программы (недостающие размеры)
function exportMain(name, props, appSizes) {
    loadIS();
    const tint = JSON.parse(readText(OUT + '/probe/tint.json') || '{}');
    if (tint.tint) TINT = tint.tint;
    const S = OUT + '/' + name;
    sh('rm -rf ' + q(S));
    mkdir(S);
    const g = JSON.parse(readText(OUT + '/types.json') || '{"types":[],"bundles":[]}');
    let n = 0;
    g.types.forEach(function (t, i) {
        const img = wsType(t.id);
        if (img) n += exportImage(img, S + '/types/' + safe(t.id), TYPE_SIZES, props);
        if (i % 50 === 49) note('  ' + name + ': types ' + (i + 1) + ' / ' + g.types.length);
    });
    g.bundles.forEach(function (b) {
        if (exists(b.path)) n += exportImage(wsFile(b.path), S + '/bundles/' + b.folder, TYPE_SIZES, props);
    });
    settingsBundles().forEach(function (p) {
        n += exportImage(wsFile(p), S + '/settings/' + safe(p.split('/').pop()), TYPE_SIZES, props);
    });
    note('  ' + name + ': types and settings done, apps...');
    apps().forEach(function (p) {
        n += exportImage(wsFile(p), S + '/apps/' + safe(p.split('/').pop()), appSizes, props);
    });
    return name + ': images ' + n;
}

// Шаг 3: папки — обычная и особые, по умолчанию и каждым цветом (если IconServices красит папки)
function foldersMain() {
    loadIS();
    const tint = JSON.parse(readText(OUT + '/probe/tint.json') || '{}');
    if (tint.tint) TINT = tint.tint;
    const S = OUT + '/folders';
    mkdir(S);
    const empty = OUT + '/probe/empty-folder';
    mkdir(empty);
    const kinds = {folder: empty, downloads: HOME + '/Downloads', documents: HOME + '/Documents', desktop: HOME + '/Desktop',
                   home: HOME, applications: '/Applications', library: HOME + '/Library'};
    let n = 0;
    Object.keys(kinds).forEach(function (k) {
        if (!exists(kinds[k])) return;
        n += exportImage(wsFile(kinds[k]), S + '/Default/' + k, APP_ALL, null);
        if (tint.folderTint)
            Object.keys(COLORS).forEach(function (c) {
                n += exportImage(wsFile(kinds[k]), S + '/' + c + '/' + k, APP_ALL, {__tint: COLORS[c]});
            });
    });
    return 'folders: images ' + n;
}

// ───────────── Главный процесс ─────────────

function selfPath() {
    const a = ObjC.deepUnwrap($.NSProcessInfo.processInfo.arguments) || [];
    for (let i = a.length - 1; i >= 0; --i)
        if (/\.(js|scpt)$/i.test(a[i])) return a[i];
    return '';
}

function run(argv) {
    const mode = argv && argv.length ? String(argv[0]) : '';
    if (mode === 'tint') return tintMain();
    if (mode === 'folders') return foldersMain();
    if (mode === 'export' && argv.length >= 4) return exportMain(String(argv[1]), JSON.parse(String(argv[2])), JSON.parse(String(argv[3])));

    const SELF = selfPath();
    if (!SELF) return 'Cannot find the script path. Run it as: osascript -l JavaScript ~/Downloads/export-icon-types.js';
    sh('rm -rf ' + q(OUT) + ' ' + q(HOME + '/TahoeIcons3.zip'));
    mkdir(OUT + '/probe');
    const child = function (args, log) {
        return sh('/usr/bin/osascript -l JavaScript ' + q(SELF) + ' ' + args + ' > ' + q(OUT + '/probe/' + log) + ' 2>&1; ' +
                  '/usr/bin/tail -2 ' + q(OUT + '/probe/' + log)).replace(/\n/g, ' | ');
    };
    note('TahoeIcons3: step 1/4 - finding system icon types...');
    const g = graphicTypes();
    writeText(OUT + '/types.json', JSON.stringify(g, null, 1));
    note('  plists with graphic icons: ' + g.files + ', types: ' + g.types.length + ', bundles: ' + g.bundles.length);
    note('TahoeIcons3: step 2/4 - looking for the Tinted color...');
    note('  ' + child('tint', 'tint-out.txt'));
    const tint = JSON.parse(readText(OUT + '/probe/tint.json') || '{}');
    const styles = STYLES.slice();
    if (tint.ok) {
        styles.push(['Tinted', {appearanceVariant: tint.variant, __tint: COLORS.blue}]);
        styles.push(['TintedDark', {appearanceVariant: tint.variant, appearance: 1, __tint: COLORS.blue}]);
    }
    styles.forEach(function (s, i) {
        note('TahoeIcons3: step 3/4 - style ' + s[0] + ' (' + (i + 1) + ' of ' + styles.length + '), a few minutes...');
        const sizes = /^Tinted/.test(s[0]) ? APP_ALL : APP_SMALL;
        note('  ' + child('export ' + q(s[0]) + ' ' + q(JSON.stringify(s[1])) + ' ' + q(JSON.stringify(sizes)), 'export-' + s[0] + '.txt'));
    });
    note('TahoeIcons3: step 4/4 - folders and packing...');
    note('  ' + child('folders', 'folders-out.txt'));
    sh('cd ' + q(HOME) + ' && rm -f TahoeIcons3.zip && /usr/bin/zip -qry TahoeIcons3.zip TahoeIcons3');
    sh('open -R ' + q(HOME + '/TahoeIcons3.zip'));
    note('Done: ' + HOME + '/TahoeIcons3.zip');
    return 'OK';
}
