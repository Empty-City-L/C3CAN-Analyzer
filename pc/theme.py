"""theme.py —— 深色主题常量与 ttk 样式

所有颜色 / 字体集中在本文档，UI 模块只引用常量，便于统一换肤。
"""
from __future__ import annotations

import tkinter as tk
from tkinter import ttk

# ---------------- 颜色 ----------------
BG = "#15191e"
BG_PANEL = "#1d232a"
BG_ALT = "#242c35"
BG_INPUT = "#10141a"
BG_SEL = "#2b5f86"
FG = "#d6dee6"
FG_DIM = "#8794a1"
ACCENT = "#4aa3df"
OK = "#4cc38a"
WARN = "#e3b341"
ERR = "#e5534b"
TX_COLOR = "#d2a24c"
GRID = "#2a323b"
HIT = "#3a4753"
CURVE_COLORS = ("#4aa3df", "#4cc38a", "#e3b341", "#e5534b")

# ---------------- 字体 ----------------
FONT_UI = ("Microsoft YaHei UI", 9)
FONT_UI_B = ("Microsoft YaHei UI", 9, "bold")
FONT_MONO = ("Consolas", 9)
FONT_MONO_S = ("Consolas", 8)
FONT_TITLE = ("Microsoft YaHei UI", 11, "bold")


def apply_theme(root: tk.Misc) -> ttk.Style:
    """把 ttk 默认样式改造成深色；返回 Style 便于调用方继续微调。"""
    root.configure(bg=BG)
    style = ttk.Style(root)
    try:
        style.theme_use("clam")
    except tk.TclError:
        pass

    style.configure(".", background=BG, foreground=FG, fieldbackground=BG_ALT,
                    bordercolor=BG_ALT, lightcolor=BG_PANEL, darkcolor=BG,
                    troughcolor=BG_INPUT, focuscolor=ACCENT, font=FONT_UI)
    style.configure("TFrame", background=BG)
    style.configure("Panel.TFrame", background=BG_PANEL)
    style.configure("TLabel", background=BG, foreground=FG)
    style.configure("Dim.TLabel", background=BG, foreground=FG_DIM)
    style.configure("Panel.TLabel", background=BG_PANEL, foreground=FG)
    style.configure("Title.TLabel", background=BG, foreground=ACCENT, font=FONT_TITLE)
    style.configure("Ok.TLabel", background=BG, foreground=OK, font=FONT_MONO)
    style.configure("Err.TLabel", background=BG, foreground=ERR, font=FONT_MONO)

    style.configure("TButton", background=BG_ALT, foreground=FG, padding=(8, 3),
                    borderwidth=1, relief="flat")
    style.map("TButton",
              background=[("pressed", BG_SEL), ("active", HIT), ("disabled", BG_PANEL)],
              foreground=[("disabled", FG_DIM)])
    style.configure("Accent.TButton", background="#2b5f86", foreground="#ffffff")
    style.map("Accent.TButton", background=[("pressed", BG_SEL), ("active", ACCENT)])

    style.configure("TEntry", fieldbackground=BG_INPUT, foreground=FG,
                    insertcolor=FG, padding=2)
    style.map("TEntry", fieldbackground=[("readonly", BG_ALT)])
    style.configure("TCombobox", fieldbackground=BG_INPUT, background=BG_ALT,
                    foreground=FG, arrowcolor=FG, padding=2)
    style.map("TCombobox",
              fieldbackground=[("readonly", BG_INPUT)],
              foreground=[("readonly", FG)],
              selectbackground=[("readonly", BG_INPUT)],
              selectforeground=[("readonly", FG)])
    style.configure("TSpinbox", fieldbackground=BG_INPUT, background=BG_ALT,
                    foreground=FG, arrowcolor=FG)

    style.configure("TCheckbutton", background=BG, foreground=FG)
    style.map("TCheckbutton", background=[("active", BG)], foreground=[("active", ACCENT)])
    style.configure("TRadiobutton", background=BG, foreground=FG)
    style.map("TRadiobutton", background=[("active", BG)], foreground=[("active", ACCENT)])

    style.configure("TScale", background=BG, troughcolor=BG_INPUT, bordercolor=BG_ALT)
    style.map("TScale", background=[("active", BG)])

    style.configure("TNotebook", background=BG, borderwidth=0, tabmargins=(4, 4, 4, 0))
    # padding 收窄：右侧有 8 个标签，10px 横padding 在 950px 宽度下会把
    # 最后两个标签挤出可视区（tkinter 的 Notebook 不换行也不滚动）。
    style.configure("TNotebook.Tab", background=BG_PANEL, foreground=FG_DIM,
                    padding=(6, 4), borderwidth=0)
    style.map("TNotebook.Tab",
              background=[("selected", BG_ALT), ("active", HIT)],
              foreground=[("selected", ACCENT), ("active", FG)])

    style.configure("TLabelframe", background=BG, bordercolor=BG_ALT, relief="solid")
    style.configure("TLabelframe.Label", background=BG, foreground=ACCENT, font=FONT_UI_B)

    style.configure("Treeview", background=BG_PANEL, fieldbackground=BG_PANEL,
                    foreground=FG, rowheight=20, borderwidth=0, font=FONT_MONO)
    style.configure("Treeview.Heading", background=BG_ALT, foreground=FG_DIM,
                    relief="flat", font=FONT_UI, padding=(4, 2))
    style.map("Treeview.Heading", background=[("active", HIT)], foreground=[("active", FG)])
    style.map("Treeview",
              background=[("selected", BG_SEL)],
              foreground=[("selected", "#ffffff")])

    style.configure("TScrollbar", background=BG_ALT, troughcolor=BG,
                    arrowcolor=FG_DIM, borderwidth=0)
    style.map("TScrollbar", background=[("active", HIT)])

    style.configure("TPanedwindow", background=BG)
    style.configure("Sash", sashthickness=6, gripcount=0, background=BG_ALT)
    style.configure("TProgressbar", background=ACCENT, troughcolor=BG_INPUT,
                    bordercolor=BG_ALT, lightcolor=ACCENT, darkcolor=ACCENT)

    # 下拉列表（非 ttk，用 option 数据库）
    root.option_add("*TCombobox*Listbox.background", BG_ALT)
    root.option_add("*TCombobox*Listbox.foreground", FG)
    root.option_add("*TCombobox*Listbox.selectBackground", BG_SEL)
    root.option_add("*TCombobox*Listbox.selectForeground", "#ffffff")
    root.option_add("*TCombobox*Listbox.font", FONT_UI)
    root.option_add("*Menu.background", BG_PANEL)
    root.option_add("*Menu.foreground", FG)
    root.option_add("*Menu.activeBackground", BG_SEL)
    root.option_add("*Menu.activeForeground", "#ffffff")
    return style


# ---------------- 状态圆点图标（绿色通过 / 红色失败 / 灰色无规则）----------------
_ICON_CACHE = {}


def _dot_image(color: str, size: int = 13) -> tk.PhotoImage:
    """画一个抗锯齿感不强的实心圆点（tk 只支持整数像素，够用）。"""
    img = tk.PhotoImage(width=size, height=size)
    c = (size - 1) / 2.0
    r = (size - 2) / 2.0
    rows = []
    for y in range(size):
        row = []
        for x in range(size):
            d2 = (x - c) ** 2 + (y - c) ** 2
            row.append(color if d2 <= r * r else BG_PANEL)
        rows.append("{" + " ".join(row) + "}")
    img.put(" ".join(rows), to=(0, 0))
    return img


def status_icons(master: tk.Misc) -> dict:
    """返回 {'ok': PhotoImage, 'bad': ..., 'na': ...}；同一进程内复用。"""
    key = str(master)
    if key in _ICON_CACHE:
        return _ICON_CACHE[key]
    icons = {"ok": _dot_image(OK), "bad": _dot_image(ERR), "na": _dot_image(FG_DIM)}
    _ICON_CACHE[key] = icons
    return icons


def make_text(master: tk.Misc, height: int = 8, font=FONT_MONO, **kw) -> tk.Text:
    """统一风格的只读/可编辑文本区。"""
    # width=1：不让 tk.Text 的 80 字符默认宽度撑大父容器（否则整个面板被顶宽）
    opts = dict(bg=BG_INPUT, fg=FG, insertbackground=FG, selectbackground=BG_SEL,
                selectforeground="#ffffff", relief="flat", borderwidth=0,
                highlightthickness=0, font=font, height=height, width=1, wrap="none",
                padx=4, pady=2)
    opts.update(kw)
    return tk.Text(master, **opts)


def make_canvas(master: tk.Misc, **kw) -> tk.Canvas:
    opts = dict(bg=BG_INPUT, highlightthickness=0, borderwidth=0)
    opts.update(kw)
    return tk.Canvas(master, **opts)
