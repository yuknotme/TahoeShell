// Выгрузка значков Apple с этого Mac — для TahoeShell на Windows (значки Apple не распространяем: каждый берёт их со
// своего Mac). Ничего в системе не меняет: только читает /System и программы и пишет папку в домашнюю.
//
// Запуск в Терминале (Программы → Утилиты → Терминал):
//     osascript -l JavaScript ~/Downloads/export-icons.js
// Скрипт спросит, какой стиль значков сейчас выбран (Системные настройки → Оформление → Оформление значков и виджетов:
// По умолчанию / Тёмное / Прозрачное / Однотонное). Запустите по разу для каждого стиля, переключая его между запусками,
// — всё сложится в одну папку ~/TahoeIcons и архив ~/TahoeIcons.zip (открывается в Finder). Каждый запуск — пара минут.
// Сообщения в Терминале — по-английски (ASCII): так их не испортит кодировка.
//
// Что внутри: <стиль>/settings — значки расширений «Системных настроек» (/System/Library/ExtensionKit/Extensions/*.appex),
// старых панелей (/System/Library/PreferencePanes) и самих Настроек; <стиль>/apps — значки программ (/Applications,
// /System/Applications, Утилиты, CoreServices) в размерах TahoeShell (icon@20.png …); assets — картинки каталогов
// Assets.car расширений Настроек (@1x, @2x, тёмный вариант; один раз). index-<стиль>.json — список с названиями на языке
// Mac. Цвета — sRGB.
ObjC.import('AppKit');

const app = Application.currentApplication();
app.includeStandardAdditions = true;
const fm = $.NSFileManager.defaultManager;
const HOME = ObjC.unwrap($.NSHomeDirectory());
const OUT = HOME + '/TahoeIcons';
// Размеры значков TahoeShell в пикселях: боковая панель 20, строка 22, шапка строки 27, шапка страницы 52, предупреждение
// 64 — и они же вдвое для экранов 200 %; 256 — запас
const SETTINGS_SIZES = [16, 20, 22, 24, 27, 32, 40, 44, 48, 52, 54, 64, 104, 128, 256];
// Dock: значок 40–96 pt вместе с полями сетки Apple — 48…128 px и вдвое; 256 и 512 — запас для увеличения
const APP_SIZES = [16, 20, 22, 32, 48, 64, 96, 128, 256, 512];
const ASSET_SIZES = [20, 22, 27, 40, 44, 52, 54, 104];
const STYLES = ['Default', 'Dark', 'Clear', 'Tinted'];
const log = [];
let images = 0;

function note(s) {
    log.push(s);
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
function safe(s) {
    return String(s).replace(/[\/\\:*?"<>|]/g, '_');
}

const sRGB = $.NSColorSpace.sRGBColorSpace;
let DARK = null, LIGHT = null;
try {
    DARK = $.NSAppearance.appearanceNamed($('NSAppearanceNameDarkAqua'));
    LIGHT = $.NSAppearance.appearanceNamed($('NSAppearanceNameAqua'));
} catch (e) {
    note('appearance: ' + e);
}

// Картинка → PNG ровно w×h пикселей, sRGB, с прозрачностью; dark — в тёмном оформлении
function png(img, w, h, path, dark) {
    w = Math.max(1, Math.round(w));
    h = Math.max(1, Math.round(h));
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
        ctx.setImageInterpolation(3); // высокое качество
    } catch (e) {}
    let was = null;
    if (DARK && LIGHT) {
        try {
            was = $.NSAppearance.currentAppearance;
            $.NSAppearance.setCurrentAppearance(dark ? DARK : LIGHT);
        } catch (e) {
            was = null;
        }
    }
    try {
        img.drawInRectFromRectOperationFraction($.NSMakeRect(0, 0, w, h), $.NSZeroRect, 2, 1.0);
    } finally {
        if (was) {
            try {
                $.NSAppearance.setCurrentAppearance(was);
            } catch (e) {}
        }
        $.NSGraphicsContext.restoreGraphicsState;
    }
    const data = rep.representationUsingTypeProperties(4, $({}));
    data.writeToFileAtomically($(path), true);
    ++images;
}

function info(path) {
    const entry = {};
    try {
        entry.display = ObjC.unwrap(fm.displayNameAtPath($(path)));
    } catch (e) {}
    try {
        const d = $.NSDictionary.dictionaryWithContentsOfFile($(path + '/Contents/Info.plist'));
        if (d && !d.isNil()) {
            const v = function (k) {
                const o = d.objectForKey($(k));
                return o && !o.isNil() ? ObjC.unwrap(o) : undefined;
            };
            entry.id = v('CFBundleIdentifier');
            entry.name = v('CFBundleName');
            entry.displayName = v('CFBundleDisplayName');
            entry.exe = v('CFBundleExecutable');
            entry.dict = d;
        }
    } catch (e) {
        note('info ' + path + ': ' + e);
    }
    return entry;
}

function exportIcon(path, dir, sizes) {
    mkdir(dir);
    try {
        const icon = $.NSWorkspace.sharedWorkspace.iconForFile($(path));
        sizes.forEach(function (s) {
            png(icon, s, s, dir + '/icon@' + s + '.png');
        });
    } catch (e) {
        note('icon ' + path + ': ' + e);
    }
}

function exportAssets(path, dir) {
    const cars = sh('/usr/bin/find ' + q(path) + ' -name Assets.car 2>/dev/null').split(/[\r\n]+/).filter(Boolean);
    cars.forEach(function (car, ci) {
        const json = sh('/usr/bin/assetutil -I ' + q(car) + ' 2>/dev/null');
        if (!json) return;
        const sub = dir + (ci ? '-' + ci : '');
        mkdir(sub);
        writeText(sub + '/assets.json', json);
        writeText(sub + '/car-path.txt', car);
        let items = [];
        try {
            items = JSON.parse(json);
        } catch (e) {
            note('json ' + car + ': ' + e);
            return;
        }
        const names = {};
        items.forEach(function (it) {
            const t = String(it.AssetType || '');
            if (!it.Name || !/Image|Vector|Icon/.test(t)) return;
            const n = names[it.Name] || (names[it.Name] = {dark: false});
            if (/Dark/.test(String(it.Appearance || ''))) n.dark = true;
        });
        // Пакет, которому принадлежит каталог: …/X.appex/Contents/Resources/Assets.car → …/X.appex
        const owner = car.replace(/\/Contents\/Resources\/Assets\.car$/, '').replace(/\/Resources\/Assets\.car$/, '').replace(/\/Assets\.car$/, '');
        const bundle = $.NSBundle.bundleWithPath($(owner));
        if (!bundle || bundle.isNil()) {
            note('bundle ' + owner + ': nil');
            return;
        }
        Object.keys(names).forEach(function (n) {
            try {
                const img = bundle.imageForResource($(n));
                if (!img || img.isNil()) return;
                const sz = img.size;
                const w = sz.width, h = sz.height;
                if (!(w > 0 && h > 0) || w > 600 || h > 600) return; // обои и большие картинки не нужны
                const base = sub + '/' + safe(n);
                png(img, w, h, base + '@1x.png');
                png(img, w * 2, h * 2, base + '@2x.png');
                if (names[n].dark) png(img, w * 2, h * 2, base + '-dark@2x.png', true);
                if (Math.abs(w - h) < 0.5) ASSET_SIZES.forEach(function (s) {
                    png(img, s, s, base + '@' + s + '.png');
                    if (names[n].dark) png(img, s, s, base + '-dark@' + s + '.png', true);
                });
            } catch (e) {
                note('asset ' + n + ': ' + e);
            }
        });
    });
}

// Один пакет: значок в размерах; Info.json; картинки каталога (если assetsDir)
function exportBundle(path, dir, sizes, assetsDir) {
    mkdir(dir);
    const e = info(path);
    const entry = {path: path, display: e.display, id: e.id, name: e.name, displayName: e.displayName, exe: e.exe};
    if (e.dict) {
        try {
            writeText(dir + '/Info.json', JSON.stringify(ObjC.deepUnwrap(e.dict), null, 1));
        } catch (err) {
            try {
                writeText(dir + '/Info.txt', ObjC.unwrap(e.dict.description));
            } catch (err2) {}
        }
    }
    exportIcon(path, dir, sizes);
    if (assetsDir) {
        try {
            exportAssets(path, assetsDir);
        } catch (err) {
            note('assets ' + path + ': ' + err);
        }
    }
    return entry;
}

// Значки-файлы .icns (CoreTypes: папки, Корзина, документы) — как есть, в нескольких размерах
function exportIcns(dir, out) {
    const files = list(dir).filter(function (n) {
        return /\.icns$/.test(n);
    });
    if (!files.length) return;
    mkdir(out);
    files.forEach(function (n) {
        try {
            const img = $.NSImage.alloc.initWithContentsOfFile($(dir + '/' + n));
            if (!img || img.isNil()) return;
            const base = out + '/' + safe(n.replace(/\.icns$/, ''));
            [32, 64, 128, 256].forEach(function (s) {
                png(img, s, s, base + '@' + s + '.png');
            });
        } catch (e) {
            note('icns ' + n + ': ' + e);
        }
    });
}

// Системные цвета macOS (акцент, выделение, фокус, ссылки…) в sRGB — для светлого и тёмного оформления, при текущем
// акценте; и каталоги цветов оформления (SystemAppearance.bundle) — там цвета всех акцентов
function exportColors(out) {
    const names = ['controlAccentColor', 'selectedContentBackgroundColor', 'unemphasizedSelectedContentBackgroundColor',
                   'selectedTextBackgroundColor', 'unemphasizedSelectedTextBackgroundColor', 'keyboardFocusIndicatorColor',
                   'linkColor', 'selectedMenuItemTextColor', 'alternateSelectedControlTextColor', 'selectedControlColor',
                   'controlColor', 'controlBackgroundColor', 'windowBackgroundColor', 'underPageBackgroundColor',
                   'labelColor', 'secondaryLabelColor', 'tertiaryLabelColor', 'quaternaryLabelColor', 'separatorColor',
                   'gridColor', 'findHighlightColor', 'systemBlueColor', 'systemPurpleColor', 'systemPinkColor', 'systemRedColor',
                   'systemOrangeColor', 'systemYellowColor', 'systemGreenColor', 'systemGrayColor', 'systemMintColor',
                   'systemTealColor', 'systemCyanColor', 'systemIndigoColor', 'systemBrownColor'];
    const res = {accent: sh('/usr/bin/defaults read -g AppleAccentColor 2>/dev/null').trim(),
                 highlight: sh('/usr/bin/defaults read -g AppleHighlightColor 2>/dev/null').trim(),
                 interfaceStyle: sh('/usr/bin/defaults read -g AppleInterfaceStyle 2>/dev/null').trim(), light: {}, dark: {}};
    [['light', LIGHT], ['dark', DARK]].forEach(function (a) {
        if (!a[1]) return;
        let was = null;
        try {
            was = $.NSAppearance.currentAppearance;
            $.NSAppearance.setCurrentAppearance(a[1]);
        } catch (e) {}
        names.forEach(function (n) {
            try {
                const c = $.NSColor[n];
                const rgb = c.colorUsingColorSpace(sRGB);
                if (!rgb || rgb.isNil()) return;
                res[a[0]][n] = [rgb.redComponent, rgb.greenComponent, rgb.blueComponent, rgb.alphaComponent].map(function (v) {
                    return Math.round(v * 10000) / 10000;
                });
            } catch (e) {}
        });
        if (was) {
            try {
                $.NSAppearance.setCurrentAppearance(was);
            } catch (e) {}
        }
    });
    mkdir(out);
    writeText(out + '/system-colors.json', JSON.stringify(res, null, 1));
    sh('/usr/bin/find /System/Library/CoreServices/SystemAppearance.bundle -name "*.car" 2>/dev/null').split(/[\r\n]+/).filter(Boolean).forEach(function (car) {
        const json = sh('/usr/bin/assetutil -I ' + q(car) + ' 2>/dev/null');
        if (json) writeText(out + '/' + safe(car.split('/').pop()) + '.json', json);
    });
}

function apps(dir) {
    return list(dir).filter(function (n) {
        return /\.app$/.test(n);
    }).map(function (n) {
        return dir + '/' + n;
    });
}

// Какой стиль значков выбран сейчас: подсказка из настроек (macOS 15+), выбор — за пользователем
function detectStyle() {
    const v = sh('/usr/bin/defaults read -g AppleIconAppearanceTheme 2>/dev/null').trim();
    if (/Tint/i.test(v)) return 'Tinted';
    if (/Clear/i.test(v)) return 'Clear';
    if (/Dark/i.test(v)) return 'Dark';
    return 'Default';
}

function run(argv) {
    let style = argv && argv.length ? String(argv[0]) : '';
    const found = STYLES.filter(function (s) {
        return s.toLowerCase() === style.toLowerCase();
    });
    style = found.length ? found[0] : '';
    if (!style) {
        const guess = detectStyle();
        try {
            const r = app.chooseFromList(STYLES, {
                withTitle: 'TahoeIcons',
                withPrompt: 'Which icon style is selected now?\n(System Settings > Appearance > Icon & widget style)\n' +
                    'Default / Dark / Clear / Tinted',
                defaultItems: [guess],
            });
            if (r === false) return 'Cancelled';
            style = String(r[0]);
        } catch (e) {
            style = guess;
        }
    }
    const theme = sh('/usr/bin/defaults read -g AppleIconAppearanceTheme 2>/dev/null').trim();
    const tint = sh('/usr/bin/defaults read -g AppleIconAppearanceTintColor 2>/dev/null').trim();
    note('TahoeIcons: style ' + style + ' (theme "' + theme + '", tint "' + tint + '"), macOS ' +
         ObjC.unwrap($.NSProcessInfo.processInfo.operatingSystemVersionString));
    mkdir(OUT);
    const S = OUT + '/' + style;
    sh('rm -rf ' + q(S));
    mkdir(S);
    const firstAssets = !exists(OUT + '/assets/done.txt');
    const index = {style: style, theme: theme, tint: tint, settings: [], apps: []};

    // «Системные настройки»: расширения, старые панели, сами Настройки и Пункт управления
    const settings = [];
    list('/System/Library/ExtensionKit/Extensions').forEach(function (n) {
        if (/\.appex$/.test(n)) settings.push(['ext', '/System/Library/ExtensionKit/Extensions/' + n]);
    });
    list('/System/Library/PreferencePanes').forEach(function (n) {
        if (/\.prefPane$/.test(n)) settings.push(['panes', '/System/Library/PreferencePanes/' + n]);
    });
    // Сами Настройки, Пункт управления, Dock (Корзина, стопки) и CoreTypes (папки, документы)
    ['/System/Applications/System Settings.app', '/System/Library/CoreServices/ControlCenter.app', '/System/Library/CoreServices/Dock.app',
     '/System/Library/CoreServices/CoreTypes.bundle'].forEach(function (p) {
        if (exists(p)) settings.push(['app', p]);
    });
    note('settings bundles: ' + settings.length + (firstAssets ? ' (with Assets.car pictures)' : ''));
    settings.forEach(function (s, i) {
        const name = safe(s[1].split('/').pop());
        const e = exportBundle(s[1], S + '/settings/' + name, SETTINGS_SIZES, firstAssets ? OUT + '/assets/' + name : null);
        e.group = s[0];
        e.folder = name;
        index.settings.push(e);
        if (i % 25 === 24) note('  ' + (i + 1) + ' / ' + settings.length + ', images: ' + images);
    });
    if (firstAssets) {
        exportIcns('/System/Library/CoreServices/CoreTypes.bundle/Contents/Resources', OUT + '/assets/CoreTypes-icns');
        exportIcns('/System/Library/CoreServices/Dock.app/Contents/Resources', OUT + '/assets/Dock-icns');
        writeText(OUT + '/assets/done.txt', 'ok');
    }

    // Программы: Apple и сторонние, что стоят на этом Mac
    let all = [];
    ['/Applications', '/Applications/Utilities', '/System/Applications', '/System/Applications/Utilities', '/System/Library/CoreServices',
     '/System/Library/CoreServices/Applications', HOME + '/Applications'].forEach(function (d) {
        all = all.concat(apps(d));
    });
    note('apps: ' + all.length);
    all.forEach(function (p, i) {
        const name = safe(p.split('/').pop());
        const e = exportBundle(p, S + '/apps/' + name, APP_SIZES, null);
        e.folder = name;
        index.apps.push(e);
        if (i % 25 === 24) note('  ' + (i + 1) + ' / ' + all.length + ', images: ' + images);
    });
    // Папки: обычная, «Загрузки», «Документы», рабочий стол, домашняя — стиль значков меняет и их
    const folders = {folder: HOME + '/Library', downloads: HOME + '/Downloads', documents: HOME + '/Documents',
                     desktop: HOME + '/Desktop', home: HOME, applications: '/Applications', trash: HOME + '/.Trash'};
    Object.keys(folders).forEach(function (k) {
        if (exists(folders[k])) exportIcon(folders[k], S + '/folders/' + k, APP_SIZES);
    });

    try {
        exportColors(OUT + '/colors-' + safe(sh('/usr/bin/defaults read -g AppleAccentColor 2>/dev/null').trim() || 'default'));
    } catch (e) {
        note('colors: ' + e);
    }
    writeText(OUT + '/index-' + style + '.json', JSON.stringify(index, null, 1));
    writeText(OUT + '/log-' + style + '.txt', log.join('\n'));
    sh('cd ' + q(HOME) + ' && rm -f TahoeIcons.zip && /usr/bin/zip -qry TahoeIcons.zip TahoeIcons');
    sh('open -R ' + q(HOME + '/TahoeIcons.zip'));
    const done = ['Default', 'Dark', 'Clear', 'Tinted'].filter(function (s) {
        return exists(OUT + '/' + s);
    });
    note('Done: ' + HOME + '/TahoeIcons.zip, images: ' + images + '. Styles so far: ' + done.join(', ') +
         (done.length < 4 ? '. Switch the icon style and run again.' : '. All 4 styles are in.'));
    return 'OK';
}
