// Значки программ для TahoeShell — без установки на Mac. Список программ вписывает TahoeShell (Настройки →
// Оформление → «Значки программ этого ПК» → «Скрипт для Mac…»): для каждой скрипт находит её Mac-версию в открытом
// каталоге Homebrew (formulae.brew.sh — ссылки на официальные установщики и их контрольные суммы), скачивает установщик
// во временную папку, открывает его как диск или архив — ничего не устанавливая и не запуская, — снимает значок
// программы так, как его рисует macOS, во всех стилях («По умолчанию», «Темное», «Прозрачное»), и сразу удаляет
// скачанное. Готовое копится в ~/TahoeIcons4: повторный запуск берёт только новые программы.
//
// Запуск в Терминале (Программы → Утилиты → Терминал):
//     osascript -l JavaScript ~/Downloads/export-app-icons.js
// Результат — ~/TahoeIcons4.zip (откроется в Finder): его — в TahoeShell, «Архив с Mac» → «Добавить…».
// Сообщения в Терминале — по-английски (ASCII): так их не испортит кодировка.

// Программы этого компьютера Windows (вписывает TahoeShell): название, имя exe, издатель
const WANTED = [ /*TAHOESHELL_LIST*/ ];

// ───────────── Подбор Mac-версии (чистый JavaScript: TahoeShell проверяет его на Windows тем же каталогом) ─────────────
// MATCH-BEGIN

// Установщики больше этого не качаем (DaVinci Resolve, Office — гигабайты): в отчёт
const MAX_MB = 1200;

// Ключ названия — как в TahoeShell (platform/MacIcons): строчные буквы и цифры; «Desktop», «Browser», «App», версия,
// «(x64)» на конце не в счёт: «Telegram Desktop» = «Telegram», «FL Studio 21» = «FL Studio»
function key(s) {
    s = String(s || '').toLowerCase().replace(/\.(app|exe|lnk)$/, '').replace(/\([^)]*\)/g, ' ');
    s = s.replace(/(^|[\s\-_])(x64|x86|64-bit|32-bit|64bit|32bit|amd64|arm64)(?=$|[\s\-_])/g, ' ');
    for (let prev = ''; prev !== s;) {
        prev = s;
        s = s.replace(/[\s.\-_]+v?\d[\d.]*\s*$/, '').replace(/\s+(desktop|browser|app)\s*$/, '');
    }
    return s.replace(/[^a-z0-9Ѐ-ӿ]/g, '');
}

// Слова издателя, которые ни о ком не говорят
const STOP = {};
('inc ltd llc corp corporation company gmbh pte pty ag ab sa srl bv oy kg co the and of for limited group holdings software technologies ' +
 'technology tech games game studio studios foundation team labs lab interactive entertainment media digital development developers systems ' +
 'solutions international apps app oss open source project community contributors network networks services online audio').split(' ')
    .forEach(function (w) {
        STOP[w] = true;
    });
// Части адресов и идентификаторов, общие для всех
const COMMON = {};
('https http www com org net app apps download downloads release releases github githubusercontent objects cdn static files latest stable ' +
 'macos darwin universal arm64 x86_64 desktop client installer setup update updates dist assets storage amazonaws cloudfront akamai ' +
 'application support the edge').split(' ').forEach(function (w) {
    COMMON[w] = true;
});

// Издатель-владелец и его марки: Minecraft выпускает Mojang (Microsoft), CapCut — Lemon (ByteDance)
const PARENT = {
    microsoft: ['mojang', 'skype', 'github', 'linkedin'],
    bytedance: ['lemon', 'capcut', 'lark', 'tiktok'],
    universal: ['uaudio'],
    meta: ['facebook', 'oculus', 'whatsapp', 'instagram'],
    google: ['youtube', 'android'],
};

function words(s, min) {
    return String(s || '').toLowerCase().split(/[^a-z0-9]+/).filter(function (t) {
        return t.length >= min;
    });
}

// Идентификаторы программ из каталога (что закрыть и удалить при удалении: com.valvesoftware.steam…)
function bundleIds(c) {
    const ids = [];
    const walk = function (v) {
        if (typeof v === 'string') {
            const m = v.match(/[a-z0-9-]+\.[a-z0-9-]+\.[a-z0-9.-]+/gi);
            if (m) m.forEach(function (x) {
                ids.push(x.toLowerCase());
            });
        } else if (Array.isArray(v)) v.forEach(walk);
        else if (v && typeof v === 'object') Object.keys(v).forEach(function (k) {
            walk(v[k]);
        });
    };
    (c.artifacts || []).forEach(function (a) {
        if (a && (a.uninstall || a.zap)) walk([a.uninstall, a.zap]);
    });
    return ids;
}

function indexCasks(list) {
    const byKey = {};
    list.forEach(function (c) {
        if (c.disabled) return;
        const apps = [];
        let pkg = false;
        (c.artifacts || []).forEach(function (a) {
            if (a && a.app) a.app.forEach(function (x) {
                if (typeof x === 'string') apps.push(x);
                else if (x && x.target) apps.push(x.target);
            });
            if (a && (a.pkg || a.installer)) pkg = true;
        });
        // Пакет .pkg (Teams, Zoom, FL Studio) или программа-установщик: какая программа внутри — по тому, что каталог
        // удаляет из «Программ», по id пакета (com.microsoft.package.Microsoft_Word.app) или по названию
        if (!apps.length && pkg) {
            const text = JSON.stringify(c.artifacts || []);
            const del = text.match(/\/Applications\/([^"\/]+\.app)"/);
            const id = text.match(/\.package\.([A-Za-z0-9_]+)\.app"/);
            const manual = text.match(/"manual":"([^"]+\.app)"/);
            apps.push(del ? del[1] : id ? id[1].replace(/_/g, ' ') + '.app' : manual ? manual[1] : (c.name || [c.token])[0] + '.app');
        }
        if (!apps.length || !c.url) return;
        const e = {token: c.token, name: (c.name || [c.token])[0], app: apps[0].split('/').pop(), url: c.url, sha256: c.sha256,
                   homepage: c.homepage || '', desc: c.desc || '', ids: bundleIds(c), deprecated: !!c.deprecated, variations: c.variations || {},
                   specs: c.url_specs || {},
                   pkg: pkg && !c.artifacts.some(function (a) {
                       return a && a.app;
                   })};
        // Как совпало: имя в каталоге (token) — точнее всего, затем название, затем имя программы
        const add = function (k, rank) {
            const kk = key(k);
            if (!kk) return;
            (byKey[kk] = byKey[kk] || []).push({c: e, rank: rank + (e.deprecated ? 10 : 0)});
        };
        add(c.token, 0);
        (c.name || []).forEach(function (n) {
            add(n, 1);
        });
        apps.forEach(function (a) {
            add(a.split('/').pop(), 2);
        });
    });
    Object.keys(byKey).forEach(function (k) {
        byKey[k].sort(function (a, b) {
            return a.rank - b.rank;
        });
    });
    return byKey;
}

// Тот ли издатель: слово из «Компании» exe есть в идентификаторах, адресах или названии программы в каталоге (Valve —
// com.valvesoftware.steam; SpotifyAB — com.spotify.client). Издатель не известен — верим названию
function publisherOk(w, c) {
    let pub = words(w.publisher, 3).filter(function (t) {
        return !STOP[t];
    });
    if (!pub.length) return true;
    pub.slice().forEach(function (t) {
        pub = pub.concat(PARENT[t] || []);
    });
    const text = [c.token, c.name, c.homepage, c.url, c.ids.join(' ')].join(' ').toLowerCase();
    const segs = words(text, 5).filter(function (s) {
        return !COMMON[s];
    });
    return pub.some(function (t) {
        return text.indexOf(t) >= 0 || segs.some(function (s) {
            return t.indexOf(s) >= 0;
        });
    });
}

// Ключи для поиска: название; оно же без общего слова на конце («OBS Studio» → OBS, «Minecraft Launcher» → Minecraft —
// но не «Windows Security» → Windows); имя exe
function candidates(w) {
    const out = [];
    const push = function (k) {
        if (k && k.length >= 2 && out.indexOf(k) < 0) out.push(k);
    };
    push(key(w.name));
    const ws = String(w.name || '').replace(/\([^)]*\)/g, ' ').trim().split(/\s+/);
    if (ws.length >= 2 && /^(studio|launcher|player|client|editor|suite|beta|preview|classic|community|edition|free|lite)$/i.test(ws[ws.length - 1]))
        push(key(ws.slice(0, -1).join(' ')));
    if (w.exe) push(key(w.exe));
    return out;
}

// Mac-версия программы Windows: {c, why} — c пусто, если не нашлась (why — почему)
function match(w, byKey) {
    let why = 'no Mac version';
    const keys = candidates(w);
    for (let i = 0; i < keys.length; ++i) {
        const list = byKey[keys[i]] || [];
        for (let j = 0; j < list.length; ++j) {
            if (publisherOk(w, list[j].c)) return {c: list[j].c, why: 'ok'};
            why = 'other publisher: ' + list[j].c.token;
        }
    }
    return {c: null, why: why};
}

// Какая из программ в установщике — нужная: имя из каталога, затем совпадение названия (в пакете Word есть и
// Microsoft AutoUpdate, в пакете FL Studio — FL Cloud Plugins), затем ближе к корню. У пакетов .pkg имя программы
// угадано по тому, что каталог удаляет, — это только подсказка
function pickApp(paths, c, w) {
    const want = key(c.app), names = [key(c.name), key(w.name)];
    let best = '', bestScore = -1;
    paths.forEach(function (p) {
        const k = key(p.split('/').pop());
        let score = 0;
        if (k === want) score = c.pkg ? 1 : 4;
        if (names.indexOf(k) >= 0) score = Math.max(score, 3);
        else if (names.some(function (n) {
            return n && (k.indexOf(n) >= 0 || n.indexOf(k) >= 0);
        })) score = Math.max(score, 2);
        if (/uninstall|updater|autoupdate|helper|crash|report/i.test(p.split('/').pop())) score -= 2;
        score -= p.split('/').length * 0.01;
        if (score > bestScore) best = p, bestScore = score;
    });
    return best;
}

// Имена macOS в каталоге Homebrew по номеру версии
const MACOS = {27: 'golden_gate', 26: 'tahoe', 15: 'sequoia', 14: 'sonoma', 13: 'ventura', 12: 'monterey', 11: 'big_sur', 10: 'catalina'};

// Установщик для этого Mac. Основная ссылка каталога — для Apple Silicon на новейшей macOS; где для другого процессора или
// macOS установщик другой, он в вариантах: «tahoe» — Intel на Tahoe, «arm64_sequoia» — Apple Silicon на Sequoia. Нет
// варианта — подходит основной (часто он universal)
function forMac(c, host, major) {
    const name = MACOS[major];
    const v = name ? (c.variations || {})[(host === 'arm64' ? 'arm64_' : '') + name] : null;
    if (v && v.url) return {url: v.url, sha256: v.sha256 || 'no_check'};
    return {url: c.url, sha256: c.sha256};
}

// Основной установщик не для этого процессора (Raycast: для Intel на Tahoe сборки нет) — новейший вариант для этого
// процессора на macOS постарше; null — такого нет
function olderForMac(c, host, major, tried) {
    const v = c.variations || {};
    for (let n = major - 1; n >= 10; --n) {
        if (!MACOS[n]) continue;
        const x = v[(host === 'arm64' ? 'arm64_' : '') + MACOS[n]];
        if (x && x.url && x.url !== tried) return {url: x.url, sha256: x.sha256 || 'no_check'};
    }
    return null;
}

// Запустится ли программа на этом Mac: в её исполняемом файле (вывод `file`) есть процессор Mac; на Apple Silicon
// годится и Intel (Rosetta). Иначе macOS рисует на значке перечёркнутый круг — такой значок не берём
function archOk(fileOutput, host) {
    const s = String(fileOutput || '');
    if (!/Mach-O/.test(s)) return true; // не разобрали — пусть решает macOS
    if (host === 'arm64') return /arm64|x86_64/.test(s);
    return /x86_64/.test(s);
}

// MATCH-END

if (typeof ObjC !== 'undefined') ObjC.import('AppKit');
const app = typeof Application !== 'undefined' ? Application.currentApplication() : null;
if (app) app.includeStandardAdditions = true;
const fm = typeof $ !== 'undefined' ? $.NSFileManager.defaultManager : null;
const HOME = fm ? ObjC.unwrap($.NSHomeDirectory()) : '';
const OUT = HOME + '/TahoeIcons4';
const TMP = '/tmp/tahoeicons4';
const SIZES = [16, 18, 20, 22, 24, 26, 28, 30, 32, 34, 36, 38, 40, 42, 44, 48, 64, 96, 128, 256, 512];
const STYLES = [['Default', null], ['Dark', {appearance: 1}], ['Clear', {appearanceVariant: 2}], ['ClearDark', {appearanceVariant: 2, appearance: 1}]];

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
function plist(path) {
    try {
        const d = $.NSDictionary.dictionaryWithContentsOfFile($(path));
        return d && !d.isNil() ? ObjC.deepUnwrap(d) : null;
    } catch (e) {
        return null;
    }
}

function png(img, w, h, path) {
    let rep = $.NSBitmapImageRep.alloc.initWithBitmapDataPlanesPixelsWidePixelsHighBitsPerSampleSamplesPerPixelHasAlphaIsPlanarColorSpaceNameBytesPerRowBitsPerPixel(
        null, w, h, 8, 4, true, false, $.NSCalibratedRGBColorSpace, 0, 0);
    try {
        const tagged = rep.bitmapImageRepByRetaggingWithColorSpace($.NSColorSpace.sRGBColorSpace);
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
    rep.representationUsingTypeProperties(4, $({})).writeToFileAtomically($(path), true);
}

// ───────────── IconServices (стили — как в export-icon-styles.js) ─────────────

let ISD = null;
function loadIS() {
    if (ISD) return;
    try {
        $.NSBundle.bundleWithPath($('/System/Library/PrivateFrameworks/IconServices.framework')).load;
    } catch (e) {}
    ISD = $.NSClassFromString($('ISImageDescriptor'));
}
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
function renderIcon(icon, px, props) {
    const d = ISD.alloc.initWithSizeScale($.NSMakeSize(px, px), 1);
    Object.keys(props).forEach(function (k) {
        d.setValueForKey($(props[k]), $(k));
    });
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
    return cg ? $.NSImage.alloc.initWithCGImageSize(cg, $.NSMakeSize(px, px)) : null;
}

// Шаг для отдельного процесса: значок одной программы во всех стилях. argv: путь к .app, имя папки
function renderMain(appPath, folder) {
    loadIS();
    const img = $.NSWorkspace.sharedWorkspace.iconForFile($(appPath));
    const icon = iconOfImage(img);
    let n = 0;
    STYLES.forEach(function (st) {
        const dir = OUT + '/' + st[0] + '/apps/' + folder;
        mkdir(dir);
        SIZES.forEach(function (s) {
            try {
                const im = st[1] ? (icon && ISD ? renderIcon(icon, s, st[1]) : null) : img;
                if (!im) return;
                png(im, s, s, dir + '/icon@' + s + '.png');
                ++n;
            } catch (e) {}
        });
    });
    return 'images ' + n;
}

// ───────────── Каталог Homebrew и установщики ─────────────

function casks() {
    const file = TMP + '/cask.json';
    if (!exists(file)) sh('/usr/bin/curl -sL --fail --max-time 300 -o ' + q(file) + ' https://formulae.brew.sh/api/cask.json');
    try {
        return indexCasks(JSON.parse(readText(file)));
    } catch (e) {
        return null;
    }
}

// Как просить установщик — как Homebrew: обычным curl, а браузером — только где каталог так велит (url_specs:
// user_agent :fake / :browser), с его referer и cookies. Браузеру иные сайты отдают страницу вместо файла (VideoLAN —
// выбор зеркала: «checksum differs» у VLC в первом запуске v2)
const BROWSER_UA = 'Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/17.0 Safari/605.1.15';
function curlOpts(c, browser) {
    const s = c.specs || {};
    if (browser === undefined) browser = s.user_agent === ':fake' || s.user_agent === ':browser';
    let o = browser ? ' -A ' + q(BROWSER_UA) : '';
    if (typeof s.referer === 'string') o += ' -e ' + q(s.referer);
    if (s.cookies && typeof s.cookies === 'object') o += ' -b ' + q(Object.keys(s.cookies).map(function (k) {
        return k + '=' + s.cookies[k];
    }).join('; '));
    return o;
}

// Размер установщика в МБ (заголовки ответа; 0 — сервер не сказал)
function sizeMB(c) {
    const h = sh('/usr/bin/curl -sIL --max-time 60' + curlOpts(c) + ' ' + q(c.url) + ' | /usr/bin/grep -i "^content-length" | /usr/bin/tail -1');
    const n = parseInt((h.split(':')[1] || '').trim(), 10);
    return n > 0 ? Math.round(n / 1048576) : 0;
}

// Скачать установщик (c.url — уже для этого Mac) и найти в нём программу: диск, zip, pkg, tar, а ещё pkg на диске
// (FL Studio). {path} — нашлась и запустится на этом Mac; {why} — почему нет
function fetchApp(c, w, work, host) {
    const file = work + '/download';
    note('    downloading ' + c.url.split('/').slice(0, 3).join('/') + '/...');
    const get = function (browser) {
        sh('/bin/rm -f ' + q(file));
        sh('/usr/bin/curl -sL --fail --max-time 1800' + curlOpts(c, browser) + ' -o ' + q(file) + ' ' + q(c.url));
    };
    const browser = (c.specs || {}).user_agent === ':fake' || (c.specs || {}).user_agent === ':browser';
    get(browser);
    // Пришла страница, а не файл — тот же адрес другим способом
    if (exists(file) && /HTML|XML/i.test(sh('/usr/bin/file -b ' + q(file)))) get(!browser);
    if (!exists(file)) return {why: 'download failed'};
    if (c.sha256 && c.sha256 !== 'no_check') {
        const got = sh('/usr/bin/shasum -a 256 ' + q(file)).split(' ')[0];
        if (got !== c.sha256) return {why: 'checksum differs'};
    }
    const kind = sh('/usr/bin/file -b ' + q(file));
    const x = work + '/x';
    mkdir(x);
    const roots = [x];
    let pkgs = 0;
    // Пакет .pkg раскрывается во временную папку (ничего не устанавливая)
    const expand = function (pkg) {
        const dest = work + '/pkg' + (++pkgs);
        sh('/usr/sbin/pkgutil --expand-full ' + q(pkg) + ' ' + q(dest) + ' > /dev/null 2>&1');
        roots.push(dest);
    };
    // Диск: только чтение, без окна Finder; лицензию (если есть) принимаем «y» — это только чтение значка
    const attach = function () {
        sh('/usr/bin/yes | PAGER=true /usr/bin/hdiutil attach -nobrowse -readonly -noautoopen -noverify -mountpoint ' + q(x) + ' ' + q(file) +
           ' > /dev/null 2>&1');
    };
    let tried = false;
    if (/Zip archive/i.test(kind)) {
        sh('/usr/bin/ditto -x -k ' + q(file) + ' ' + q(x));
    } else if (/xar archive/i.test(kind)) {
        expand(file);
    } else if (/POSIX tar|gzip compressed|XZ compressed|bzip2 compressed/i.test(kind) && !/\.dmg(\?|$)/i.test(c.url)) {
        sh('/usr/bin/tar -xf ' + q(file) + ' -C ' + q(x));
    } else {
        attach();
        tried = true;
    }
    const apps = function () {
        let list = [];
        roots.forEach(function (r) {
            list = list.concat(sh('/usr/bin/find ' + q(r) + ' -maxdepth 8 -type d -name "*.app" -prune 2>/dev/null').split('\n').filter(Boolean));
        });
        return list;
    };
    let list = apps();
    if (!list.length && !tried) {
        attach(); // тип не узнали по содержимому — вдруг это всё-таки диск
        list = apps();
    }
    if (!list.length) {
        sh('/usr/bin/find ' + q(x) + ' -maxdepth 3 -name "*.pkg" 2>/dev/null').split('\n').filter(Boolean).slice(0, 3).forEach(expand);
        list = apps();
    }
    const found = pickApp(list, c, w);
    if (!found) return {why: 'no app inside (' + kind.slice(0, 40) + ')'};
    const p = plist(found + '/Contents/Info.plist') || {};
    if (p.CFBundleExecutable && !archOk(sh('/usr/bin/file -b ' + q(found + '/Contents/MacOS/' + p.CFBundleExecutable)), host))
        return {why: 'only for ' + (host === 'arm64' ? 'Intel' : 'Apple Silicon') + ' Macs'};
    return {path: found};
}

function cleanup(work) {
    sh('/usr/bin/hdiutil detach ' + q(work + '/x') + ' -force > /dev/null 2>&1');
    sh('/bin/rm -rf ' + q(work));
}

function info(path) {
    const e = {};
    try {
        e.display = ObjC.unwrap(fm.displayNameAtPath($(path)));
    } catch (x) {}
    const p = plist(path + '/Contents/Info.plist') || {};
    e.id = p.CFBundleIdentifier;
    e.name = p.CFBundleName;
    e.displayName = p.CFBundleDisplayName;
    return e;
}

function selfPath() {
    const a = ObjC.deepUnwrap($.NSProcessInfo.processInfo.arguments) || [];
    for (let i = a.length - 1; i >= 0; --i)
        if (/\.(js|scpt)$/i.test(a[i])) return a[i];
    return '';
}

function run(argv) {
    if (argv && argv.length >= 3 && String(argv[0]) === 'render') return renderMain(String(argv[1]), String(argv[2]));
    if (!WANTED.length) return 'The list of programs is empty. Make this script in TahoeShell: Settings > Appearance > Script for Mac.';
    const SELF = selfPath();
    mkdir(OUT);
    mkdir(TMP);
    // Этот Mac: процессор (у Intel и Apple Silicon установщики бывают разные) и версия macOS
    const HOST = sh('/usr/sbin/sysctl -n hw.optional.arm64 2>/dev/null').trim() === '1' ? 'arm64' : 'x86_64';
    const MAJOR = parseInt(sh('/usr/bin/sw_vers -productVersion').split('.')[0], 10) || 26;
    note('TahoeIcons4: ' + WANTED.length + ' programs, this Mac: ' + HOST + ', macOS ' + MAJOR + '. Reading the Homebrew catalog...');
    const byKey = casks();
    if (!byKey) return 'Cannot read the Homebrew catalog (no internet?)';
    const indexFile = OUT + '/apps.json';
    let index = [];
    try {
        index = JSON.parse(readText(indexFile) || '[]');
    } catch (e) {}
    // Снятое первой версией скрипта (без проверки процессора: значок мог выйти с перечёркнутым кругом) — заново
    const V = 2;
    const done = {}, byToken = {};
    index.forEach(function (e) {
        if ((e.v || 1) < V) return;
        done[e.windows] = true;
        if (e.token) byToken[e.token] = e;
    });
    // Прежняя запись программы и её значки (если папка больше никому не нужна)
    const dropOld = function (name) {
        const old = index.filter(function (e) {
            return e.windows === name;
        });
        if (!old.length) return;
        index = index.filter(function (e) {
            return e.windows !== name;
        });
        old.forEach(function (e) {
            if (index.some(function (x) {
                return x.folder === e.folder;
            })) return;
            STYLES.forEach(function (st) {
                sh('/bin/rm -rf ' + q(OUT + '/' + st[0] + '/apps/' + e.folder));
            });
        });
        writeText(indexFile, JSON.stringify(index, null, 1));
    };
    const report = [];
    WANTED.forEach(function (w, i) {
        const label = (i + 1) + '/' + WANTED.length + ' ' + w.name;
        if (done[w.name]) return;
        dropOld(w.name);
        const m = match(w, byKey);
        if (!m.c) {
            report.push(m.why + ': ' + w.name);
            return;
        }
        const c = m.c;
        // Та же программа Mac уже снята (Roblox и Roblox Player) — ещё одно название к тем же значкам
        const same = byToken[c.token];
        if (same) {
            index.push({windows: w.name, exe: w.exe || '', folder: same.folder, token: c.token, name: same.name, displayName: same.displayName,
                        display: same.display, id: same.id, v: V, arch: HOST});
            writeText(indexFile, JSON.stringify(index, null, 1));
            report.push('ok: ' + w.name + ' -> ' + same.folder + ' (same as ' + same.windows + ')');
            return;
        }
        const dl = Object.assign({}, c, forMac(c, HOST, MAJOR));
        const mb = sizeMB(dl);
        if (mb > MAX_MB) {
            report.push('too big (' + mb + ' MB): ' + w.name + ' (' + c.token + ')');
            return;
        }
        note(label + ' -> ' + c.name + ' (' + c.token + (mb ? ', ' + mb + ' MB' : '') + ')');
        const work = TMP + '/' + safe(c.token);
        cleanup(work);
        mkdir(work);
        try {
            let got = fetchApp(dl, w, work, HOST);
            const older = !got.path && /^only for/.test(got.why) ? olderForMac(c, HOST, MAJOR, dl.url) : null;
            if (older) {
                note('    trying the build for an older macOS');
                cleanup(work);
                mkdir(work);
                got = fetchApp(Object.assign({}, c, older), w, work, HOST);
            }
            if (!got.path) {
                report.push(got.why + ': ' + w.name + ' (' + c.token + ')');
                return;
            }
            const appPath = got.path;
            const folder = safe(appPath.split('/').pop());
            const r = sh('/usr/bin/osascript -l JavaScript ' + q(SELF) + ' render ' + q(appPath) + ' ' + q(folder) + ' 2>&1 | /usr/bin/tail -1').trim();
            const e = info(appPath);
            const entry = {windows: w.name, exe: w.exe || '', folder: folder, token: c.token, name: e.name, displayName: e.displayName,
                           display: e.display, id: e.id, v: V, arch: HOST};
            index.push(entry);
            byToken[c.token] = entry;
            writeText(indexFile, JSON.stringify(index, null, 1));
            report.push('ok: ' + w.name + ' -> ' + folder + ' (' + r + ')');
        } catch (e) {
            report.push('error: ' + w.name + ': ' + e);
        } finally {
            cleanup(work);
        }
    });
    writeText(OUT + '/report.txt', report.join('\n'));
    sh('cd ' + q(HOME) + ' && rm -f TahoeIcons4.zip && /usr/bin/zip -qry TahoeIcons4.zip TahoeIcons4');
    sh('open -R ' + q(HOME + '/TahoeIcons4.zip'));
    const ok = report.filter(function (r) {
        return /^ok/.test(r);
    }).length;
    note('Done: ' + HOME + '/TahoeIcons4.zip - new icons: ' + ok + ', in total: ' + index.length + '. Details: ~/TahoeIcons4/report.txt');
    return 'OK';
}
