#pragma once
#include "common.h"

// Действия с файлами и папками для меню рабочего стола: только документированные функции оболочки Windows
// (IFileOperation, IShellLink, буфер обмена OLE, SHAssocEnumHandlers…). Вызывать в потоке с COM (STA, StaThread),
// не в потоке интерфейса: функции могут показывать окна Windows (подтверждение, ход копирования, «Открыть с
// помощью») и ждать их.
namespace tahoe::shellops {

// Как двойной щелчок: действие по умолчанию (папка — Проводник, файл — его программа)
bool open(const std::vector<std::wstring>& parsing);
// В Корзину — с отменой (Ctrl+Z в Проводнике); подтверждение — по настройке Корзины пользователя
bool trash(const std::vector<std::wstring>& paths, HWND owner);
// «Дублировать» Finder: копия рядом — «X копия», «X копия 2»… (с ходом операции и разрешением конфликтов Windows)
std::vector<std::wstring> duplicate(const std::vector<std::wstring>& paths, HWND owner);
// «Создать псевдоним»: ярлык рядом — «X псевдоним»
std::vector<std::wstring> makeAliases(const std::vector<std::wstring>& paths);
// «Сжать»: ZIP рядом — «X.zip» (один объект) или «Архив.zip». Свой упаковщик (platform/Zip): «Сжатая ZIP-папка»
// Windows не работает, если ZIP-файлы открывает WinRAR или 7-Zip. Дольше секунды — окно хода Windows с «Отмена»
std::wstring compress(const std::vector<std::wstring>& paths);
// Новая папка: «Новая папка», «Новая папка 2»…; путь созданной
std::wstring newFolder(const std::wstring& parent);

// Буфер обмена — в том же виде, что у Проводника (объекты оболочки + CF_HDROP + «копировать/переместить»)
ComPtr<IDataObject> fileData(const std::vector<std::wstring>& paths,bool cut);
bool copyToClipboard(const std::vector<std::wstring>& paths, bool cut);
bool copyText(const std::wstring& text, HWND owner = nullptr);
bool copyPathsAsText(const std::vector<std::wstring>& paths); // «Скопировать путь»: "C:\…" по строке
bool clipboardHasFiles();                                     // можно звать из любого потока
bool paste(const std::wstring& folder, HWND owner);           // вставить скопированное или вырезанное

// Свойства Windows (page — сразу на вкладке: «Customize», «Security»…; nullptr — первая)
void properties(const std::wstring& parsing, HWND owner, const wchar_t* page = nullptr);

// «Открыть в программе»
struct OpenWithApp {
    std::wstring name;
    bool isDefault = false;
};
std::vector<OpenWithApp> openWithApps(const std::wstring& path);
bool openWith(const std::wstring& path, int index); // index — из openWithApps
void openWithDialog(const std::wstring& path, HWND owner);

// Терминал в папке: Windows Terminal (новая вкладка последнего окна или новое окно), без него — PowerShell
void terminal(const std::wstring& folder, bool newTab);
bool setWallpaper(const std::wstring& image);   // обои на всех мониторах
void runAsAdmin(const std::wstring& path);
void showOriginal(const std::wstring& linkPath); // у ярлыка: папка с оригиналом, оригинал выделен
bool emptyRecycleBin(HWND owner);                // с подтверждением и ходом Windows; очищена — звук Корзины (uisound)
// ZIP открывает «Сжатая ZIP-папка» Windows (а не WinRAR, 7-Zip…): тогда у ZIP-файла в меню Windows есть «Извлечь все…»
bool zipFoldersEnabled();

bool isImage(const std::wstring& path);
bool isExecutable(const std::wstring& path);
bool isZip(const std::wstring& path);
std::wstring uiPageName(const wchar_t* english); // название вкладки свойств на языке Windows («Customize» → «Настройка»)

} // namespace tahoe::shellops
