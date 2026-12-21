/* 该文件作用：统一三个窗口的字体、深色主题和 WSL 中文回退。 */
#pragma once
#include <QtWidgets>

// 初始化界面（输入：应用实例；输出：无返回值，优先选择支持中文的字体）
inline void applyTheme(QApplication& app){
    app.setStyle("Fusion");
    QString family="Noto Sans CJK SC";
    if(!QFontDatabase::families().contains(family)){
        // 从 WSL 挂载盘一次读入，避免跨文件系统映射字体时取不到字形。
        auto loadFont=[](QString path){
            QFile file(path);
            if(!file.open(QIODevice::ReadOnly)) return -1;
            return QFontDatabase::addApplicationFontFromData(file.readAll());
        };
        int id=loadFont("/mnt/c/Windows/Fonts/msyh.ttc");
        loadFont("/mnt/c/Windows/Fonts/msyhbd.ttc");
        family=QFontDatabase::applicationFontFamilies(id).value(0,app.font().family());
    }
    app.setStyleSheet(QString("QWidget {font-family:'%1';}").arg(family)+R"(
        QWidget {color:#e4edf9;background:#0a1220;font-size:14px;}
        QLabel#status {font-size:17px;font-weight:bold;}
        QLabel#muted {color:#93a9c4;font-size:13px;}
        QCheckBox {spacing:9px;}
        QCheckBox::indicator {width:16px;height:16px;border-radius:5px;border:1px solid #55708c;background:#192b40;}
        QCheckBox::indicator:checked {background:#4cdbc1;border:3px solid #265d59;width:12px;height:12px;}
        QTableView::item {padding:5px;}
        QHeaderView::section:horizontal {background:#203149;color:#abc4dc;border:0;padding:10px;}
        QScrollBar:vertical {background:#0d1827;width:10px;}
        QScrollBar::handle:vertical {background:#425a75;border-radius:5px;min-height:22px;}
        QScrollBar::add-line:vertical,QScrollBar::sub-line:vertical {height:0;}
        QLabel {background:transparent;}
        QLabel#brand,QLabel#title {font-size:23px;font-weight:bold;padding:8px 0;}
        QLabel#brand,QLabel#accent {color:#60e1cf;}
        QGroupBox {background:#131f2f;border:1px solid #283b50;border-radius:10px;margin-top:16px;padding:15px 5px 8px;}
        QGroupBox::title {subcontrol-origin:margin;left:16px;color:#93b5d3;}
        QListWidget,QTableView,QPlainTextEdit {background:#101c2b;border:1px solid #28394e;border-radius:6px;alternate-background-color:#162438;gridline-color:#25364a;}
        QListWidget::item {padding:15px 12px;margin:4px;border-radius:6px;}
        QListWidget::item:selected,QTableView::item:selected {background:#174647;color:#79f6df;}
        QHeaderView::section,QPushButton,QComboBox,QAbstractSpinBox {background:#1c2e43;padding:8px;border:1px solid #31465c;border-radius:5px;}
        QPushButton:hover {background:#29546a;}
        QPushButton#primary:hover {background:#80f2da;}
        QPushButton {padding:9px 14px;font-weight:bold;border-radius:7px;}
        QPushButton#primary {background:#56deca;color:#082527;font-weight:bold;}
        QPushButton:disabled {color:#8799aa;background:#202b39;}
        QPlainTextEdit {padding:8px;}
        QSlider::groove:horizontal {height:6px;background:#31465c;border-radius:3px;}
        QSlider::sub-page:horizontal {background:#56deca;border-radius:3px;}
        QSlider::handle:horizontal {width:16px;background:#b0fff1;margin:-5px 0;border-radius:8px;}
    )");
    app.setFont(QFont(family,11));
}
