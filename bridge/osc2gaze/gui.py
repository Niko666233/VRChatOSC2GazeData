"""OSC2Gaze 图形界面（tkinter）。

四个页签：输入/转发、眼追输出、模拟器、日志。
所有耗时/阻塞的事都在后台线程里，界面只通过 Queue + after() 轮询刷新。
"""

from __future__ import annotations

import os
import queue
import subprocess
import tkinter as tk
import traceback
from tkinter import messagebox, ttk
from typing import Any, Dict, Optional

from . import APP_NAME, __version__
from . import i18n
from .bridge import Bridge
from .config import Config
from .i18n import fmt, tr
from .simulator import GazeSimulator, MODES
from .status import (openxr_layer_status, steamvr_driver_registered,
                     steamvr_paths)

__all__ = ["App", "run"]

BASE_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ROOT_DIR = os.path.dirname(BASE_DIR)


class App:
    def __init__(self, cfg: Optional[Config] = None, root: Optional[tk.Tk] = None) -> None:
        self.cfg = cfg or Config.load()
        self.root = root or tk.Tk()
        i18n.set_lang(self.cfg.get("ui", "lang", "") or i18n.detect())
        self.root.title(fmt("title", app=APP_NAME, ver=__version__))
        self.root.geometry("960x700")
        self.root.minsize(880, 620)
        self.root.report_callback_exception = self._on_callback_error

        self.log_q: "queue.Queue[str]" = queue.Queue()
        self.bridge: Optional[Bridge] = None
        self.sim = GazeSimulator(host="127.0.0.1", port=9003, log=self.log)
        self.v: Dict[str, tk.Variable] = {}
        self._tick_count = 0

        self._build_style()
        self._build()
        i18n.localize_tree(self.root)
        self._load_vars()

        if bool(self.cfg.get("ui", "autostart", False)):
            self.root.after(300, self.start_bridge)
        self.root.after(200, self._pump)
        self.root.protocol("WM_DELETE_WINDOW", self.on_close)
        self.log(fmt("ready", app=APP_NAME, ver=__version__, shm="Local\\OSC2GazeShm_v1"))

    def _rebuild(self) -> None:
        """切语言用：整棵界面重建，文本会按新语言重新生成。"""
        # 先把当前界面上的值收进 cfg，重建后 _load_vars 再把它们读回来（不丢未保存的改动）
        try:
            self.cfg = Config(self.collect(), self.cfg.path)
        except Exception:
            pass
        self._save_lang()
        for child in self.root.winfo_children():
            child.destroy()
        self._build()
        i18n.localize_tree(self.root)
        self._load_vars()
        self.root.title(fmt("title", app=APP_NAME, ver=__version__))

    def _save_lang(self) -> None:
        self.cfg.set("ui", "lang", i18n.get_lang())

    def _on_lang_change(self, _event=None) -> None:
        wanted = "en" if str(self.v["ui_lang"].get()).lower().startswith(("en", "english")) else "zh"
        if wanted != i18n.get_lang():
            i18n.set_lang(wanted)
            self._rebuild()

    # ==================================================================
    # 基础
    # ==================================================================
    def _build_style(self) -> None:
        style = ttk.Style()
        try:
            style.theme_use("vista")
        except tk.TclError:
            pass
        style.configure(".", font=("Microsoft YaHei UI", 9))
        style.configure("Hint.TLabel", foreground="#666666")
        style.configure("Ok.TLabel", foreground="#1a7f37")
        style.configure("Bad.TLabel", foreground="#b42318")
        style.configure("Title.TLabel", font=("Microsoft YaHei UI", 10, "bold"))

    def _on_callback_error(self, exc_type, exc_value, exc_tb) -> None:
        text = "".join(traceback.format_exception(exc_type, exc_value, exc_tb))
        try:
            with open(os.path.join(BASE_DIR, "gui_error.txt"), "a", encoding="utf-8") as fh:
                fh.write(text + "\n")
        except OSError:
            pass
        self.log(fmt("ui_error_log", line=text.strip().splitlines()[-1]))
        try:
            messagebox.showerror(APP_NAME, fmt("ui_error", exc=exc_value))
        except tk.TclError:
            pass

    def log(self, msg: str) -> None:
        """线程安全：任何线程都可以调，主线程轮询取出。"""
        self.log_q.put(str(msg))

    def _var(self, key: str, kind="str", default: Any = "") -> tk.Variable:
        var = {"str": tk.StringVar, "int": tk.IntVar, "bool": tk.BooleanVar,
               "double": tk.DoubleVar}[kind](value=default)
        self.v[key] = var
        return var

    # ==================================================================
    # 界面搭建
    # ==================================================================
    def _build(self) -> None:
        self.root.columnconfigure(0, weight=1)
        self.root.rowconfigure(0, weight=1)

        nb = ttk.Notebook(self.root)
        nb.grid(row=0, column=0, sticky="nsew", padx=8, pady=(8, 4))
        self.nb = nb

        self.tab_io = ttk.Frame(nb, padding=10)
        self.tab_out = ttk.Frame(nb, padding=10)
        self.tab_sim = ttk.Frame(nb, padding=10)
        self.tab_log = ttk.Frame(nb, padding=10)
        nb.add(self.tab_io, text=" 1. 输入与转发 ")
        nb.add(self.tab_out, text=" 2. 眼追输出 ")
        nb.add(self.tab_sim, text=" 3. 模拟器 ")
        nb.add(self.tab_log, text=" 4. 日志 ")

        self._build_io(self.tab_io)
        self._build_out(self.tab_out)
        self._build_sim(self.tab_sim)
        self._build_log(self.tab_log)

        bar = ttk.Frame(self.root, padding=(8, 0, 8, 8))
        bar.grid(row=1, column=0, sticky="ew")
        bar.columnconfigure(3, weight=1)

        self.btn_start = ttk.Button(bar, text="启动桥接", command=self.start_bridge)
        self.btn_start.grid(row=0, column=0, padx=(0, 6))
        self.btn_stop = ttk.Button(bar, text="停止", command=self.stop_bridge, state="disabled")
        self.btn_stop.grid(row=0, column=1, padx=(0, 6))
        ttk.Button(bar, text="保存配置", command=self.save_config).grid(row=0, column=2)

        self.lbl_status = ttk.Label(bar, text="桥接：未运行", style="Hint.TLabel")
        self.lbl_status.grid(row=0, column=3, sticky="e")

        ttk.Checkbutton(bar, text="显示详情", variable=self._var("ui_details", "bool", False)).grid(
            row=0, column=4, padx=(10, 0), sticky="e")

        lang_box = ttk.Combobox(bar, width=9, state="readonly", values=["中文", "English"],
                                textvariable=self._var("ui_lang", "str", "中文"))
        lang_box.grid(row=0, column=5, padx=(8, 0), sticky="e")
        lang_box.bind("<<ComboboxSelected>>", self._on_lang_change)
        self.v["ui_lang"].set("English" if i18n.get_lang() == "en" else "中文")

    # -- 页 1 -----------------------------------------------------------
    def _build_io(self, frm: ttk.Frame) -> None:
        frm.columnconfigure(0, weight=1)

        box = ttk.LabelFrame(frm, text="OSC 输入（把外设的 OSC 目标改到本机这个端口）", padding=8)
        box.grid(row=0, column=0, sticky="ew")
        box.columnconfigure(1, weight=1)

        ttk.Label(box, text="监听地址").grid(row=0, column=0, sticky="w", pady=2)
        ttk.Entry(box, textvariable=self._var("in_host")).grid(row=0, column=1, sticky="ew", padx=6)
        ttk.Label(box, text="端口").grid(row=0, column=2, sticky="w")
        ttk.Entry(box, textvariable=self._var("in_port", "int", 9003), width=8).grid(
            row=0, column=3, sticky="w", padx=(6, 0))
        ttk.Label(box, text="EyeTrackVR / Cymple 等外设的 OSC 目标填这里；0.0.0.0 表示所有网卡。",
                  style="Hint.TLabel").grid(row=1, column=0, columnspan=4, sticky="w", pady=(4, 0))

        box2 = ttk.LabelFrame(frm, text="转发（原始字节原封不动再发一份）", padding=8)
        box2.grid(row=1, column=0, sticky="ew", pady=(10, 0))
        box2.columnconfigure(1, weight=1)

        ttk.Checkbutton(box2, text="启用转发", variable=self._var("fwd_on", "bool", True)).grid(
            row=0, column=0, sticky="w")
        ttk.Label(box2, text="目标地址").grid(row=0, column=1, sticky="e")
        ttk.Entry(box2, textvariable=self._var("fwd_host")).grid(row=0, column=2, sticky="ew", padx=6)
        ttk.Label(box2, text="端口").grid(row=0, column=3, sticky="w")
        ttk.Entry(box2, textvariable=self._var("fwd_port", "int", 9000), width=8).grid(
            row=0, column=4, sticky="w", padx=(6, 0))
        ttk.Label(box2,
                  text="VRChat 默认监听 127.0.0.1:9000。转发是整包透传，不解析、不改写，"
                       "所以 VRChat 仍能正常驱口头像。",
                  style="Hint.TLabel", wraplength=760, justify="left").grid(
            row=1, column=0, columnspan=5, sticky="w", pady=(4, 0))

        box3 = ttk.LabelFrame(frm, text="推荐接法", padding=8)
        box3.grid(row=2, column=0, sticky="ew", pady=(10, 0))
        ttk.Label(box3, justify="left", wraplength=780, text=(
            "外设 ──OSC:9003──▶ 本工具 ──原样转发:9000──▶ VRChat\n"
            "                        └─共享内存─▶ OpenXR API 层 / SteamVR 驱动 ──▶ 游戏\n"
            "如果外设已经直连 VRChat 的 9000，把本工具监听端口也改成 9000、转发目标改成 9001，"
            "VRChat 的 OSC 端口在游戏里可改（默认 9000 ↔ 9001 互换）。")).grid(row=0, column=0, sticky="w")

        frm.rowconfigure(3, weight=1)

    # -- 页 2 -----------------------------------------------------------
    def _build_out(self, frm: ttk.Frame) -> None:
        frm.columnconfigure(0, weight=1)

        box = ttk.LabelFrame(frm, text="共享内存输出", padding=8)
        box.grid(row=0, column=0, sticky="ew")
        box.columnconfigure(5, weight=1)

        ttk.Checkbutton(box, text="启用", variable=self._var("out_on", "bool", True)).grid(
            row=0, column=0, sticky="w")
        ttk.Label(box, text="输出频率").grid(row=0, column=1, sticky="e", padx=(12, 0))
        ttk.Spinbox(box, from_=30, to=240, increment=10, width=6,
                    textvariable=self._var("out_hz", "int", 90)).grid(row=0, column=2, padx=6)
        ttk.Label(box, text="Hz").grid(row=0, column=3, sticky="w")
        ttk.Label(box, text="断流超时").grid(row=0, column=4, sticky="e", padx=(16, 0))
        ttk.Spinbox(box, from_=100, to=5000, increment=100, width=7,
                    textvariable=self._var("out_timeout", "int", 800)).grid(row=0, column=5, sticky="w", padx=6)
        ttk.Label(box, text="ms").grid(row=0, column=6, sticky="w")
        ttk.Checkbutton(box, text="输出眼睑开合", variable=self._var("out_open", "bool", True)).grid(
            row=1, column=0, columnspan=3, sticky="w", pady=(6, 0))
        ttk.Label(box, text="共享内存名：Local\\OSC2GazeShm_v1（OpenXR 层与 SteamVR 驱动都读它）",
                  style="Hint.TLabel").grid(row=2, column=0, columnspan=7, sticky="w", pady=(4, 0))

        box2 = ttk.LabelFrame(frm, text="平滑与校准", padding=8)
        box2.grid(row=1, column=0, sticky="ew", pady=(10, 0))
        for col in (1, 3, 5, 7):
            box2.columnconfigure(col, weight=1)

        ttk.Label(box2, text="平滑").grid(row=0, column=0, sticky="w")
        cb = ttk.Combobox(box2, values=("oneeuro", "ema", "none"), width=10, state="readonly",
                          textvariable=self._var("flt_mode"))
        cb.grid(row=0, column=1, sticky="w", padx=6)
        ttk.Label(box2, text="EMA α").grid(row=0, column=2, sticky="e")
        ttk.Spinbox(box2, from_=0.05, to=1.0, increment=0.05, width=6,
                    textvariable=self._var("flt_alpha", "double", 0.55)).grid(row=0, column=3, sticky="w", padx=6)
        ttk.Label(box2, text="OneEuro mincutoff").grid(row=1, column=0, sticky="w", pady=(6, 0))
        ttk.Spinbox(box2, from_=0.1, to=10.0, increment=0.1, width=6,
                    textvariable=self._var("flt_cut", "double", 1.2)).grid(row=1, column=1, sticky="w", padx=6, pady=(6, 0))
        ttk.Label(box2, text="beta").grid(row=1, column=2, sticky="e", pady=(6, 0))
        ttk.Spinbox(box2, from_=0.0, to=1.0, increment=0.01, width=6,
                    textvariable=self._var("flt_beta", "double", 0.03)).grid(row=1, column=3, sticky="w", padx=6, pady=(6, 0))

        ttk.Label(box2, text="增益").grid(row=2, column=0, sticky="w", pady=(6, 0))
        ttk.Spinbox(box2, from_=0.1, to=3.0, increment=0.1, width=6,
                    textvariable=self._var("tr_gain", "double", 1.0)).grid(row=2, column=1, sticky="w", padx=6, pady=(6, 0))
        ttk.Label(box2, text="最大角度").grid(row=2, column=2, sticky="e", pady=(6, 0))
        ttk.Spinbox(box2, from_=10, to=89, increment=1, width=6,
                    textvariable=self._var("tr_max", "double", 60.0)).grid(row=2, column=3, sticky="w", padx=6, pady=(6, 0))

        chk = ttk.Frame(box2)
        chk.grid(row=3, column=0, columnspan=4, sticky="w", pady=(8, 0))
        ttk.Checkbutton(chk, text="俯仰反向", variable=self._var("tr_inv_p", "bool", False)).pack(side="left")
        ttk.Checkbutton(chk, text="偏航反向", variable=self._var("tr_inv_y", "bool", False)).pack(side="left", padx=12)
        ttk.Checkbutton(chk, text="交换左右眼", variable=self._var("tr_swap", "bool", False)).pack(side="left")

        ttk.Label(box2, text="俯仰零点").grid(row=4, column=0, sticky="w", pady=(6, 0))
        ttk.Spinbox(box2, from_=-60, to=60, increment=0.5, width=6,
                    textvariable=self._var("tr_off_p", "double", 0.0)).grid(
            row=4, column=1, sticky="w", padx=6, pady=(6, 0))
        ttk.Label(box2, text="偏航零点").grid(row=4, column=2, sticky="e", pady=(6, 0))
        ttk.Spinbox(box2, from_=-60, to=60, increment=0.5, width=6,
                    textvariable=self._var("tr_off_y", "double", 0.0)).grid(
            row=4, column=3, sticky="w", padx=6, pady=(6, 0))
        ttk.Button(box2, text="以当前姿态为零点", command=self._zero_offsets).grid(
            row=4, column=4, sticky="w", pady=(6, 0))

        box3 = ttk.LabelFrame(frm, text="安装 / 连接状态", padding=8)
        box3.grid(row=2, column=0, sticky="ew", pady=(10, 0))
        box3.columnconfigure(0, weight=1)

        self.lbl_xr_state = ttk.Label(box3, text="OpenXR API 层：检测中…")
        self.lbl_xr_state.grid(row=0, column=0, sticky="w")
        self.lbl_drv_state = ttk.Label(box3, text="SteamVR 驱动：检测中…")
        self.lbl_drv_state.grid(row=1, column=0, sticky="w", pady=(4, 0))
        self.lbl_readers = ttk.Label(box3, text="读取端心跳：—", style="Hint.TLabel")
        self.lbl_readers.grid(row=2, column=0, sticky="w", pady=(4, 0))

        btns = ttk.Frame(box3)
        btns.grid(row=0, column=1, rowspan=2, sticky="e")
        ttk.Button(btns, text="OpenXR 层目录", command=lambda: self._open_dir("openxr_layer")).pack(side="left", padx=3)
        ttk.Button(btns, text="SteamVR 驱动目录", command=lambda: self._open_dir("steamvr_driver")).pack(side="left", padx=3)
        ttk.Button(btns, text="注册 API 层（置底）", command=self._register_layer).pack(side="left", padx=3)

        frm.rowconfigure(3, weight=1)

    # -- 页 3 -----------------------------------------------------------
    def _build_sim(self, frm: ttk.Frame) -> None:
        frm.columnconfigure(0, weight=1)

        box = ttk.LabelFrame(frm, text="模拟输出目标（默认指向本工具的监听端口）", padding=8)
        box.grid(row=0, column=0, sticky="ew")
        box.columnconfigure(1, weight=1)
        ttk.Label(box, text="主机").grid(row=0, column=0, sticky="w")
        ttk.Entry(box, textvariable=self._var("sim_host")).grid(row=0, column=1, sticky="ew", padx=6)
        ttk.Label(box, text="端口").grid(row=0, column=2, sticky="w")
        ttk.Entry(box, textvariable=self._var("sim_port", "int", 9003), width=8).grid(
            row=0, column=3, sticky="w", padx=(6, 0))

        box2 = ttk.LabelFrame(frm, text="波形", padding=8)
        box2.grid(row=1, column=0, sticky="ew", pady=(10, 0))
        for col in (1, 3, 5):
            box2.columnconfigure(col, weight=1)

        ttk.Label(box2, text="模式").grid(row=0, column=0, sticky="w")
        ttk.Combobox(box2, values=MODES, width=10, state="readonly",
                     textvariable=self._var("sim_mode")).grid(row=0, column=1, sticky="w", padx=6)
        ttk.Label(box2, text="幅度").grid(row=0, column=2, sticky="e")
        ttk.Spinbox(box2, from_=1, to=45, increment=1, width=6,
                    textvariable=self._var("sim_amp", "double", 18.0)).grid(row=0, column=3, sticky="w", padx=6)
        ttk.Label(box2, text="度").grid(row=0, column=4, sticky="w")

        ttk.Label(box2, text="频率").grid(row=1, column=0, sticky="w", pady=(6, 0))
        ttk.Spinbox(box2, from_=0.05, to=3.0, increment=0.05, width=6,
                    textvariable=self._var("sim_freq", "double", 0.25)).grid(row=1, column=1, sticky="w", padx=6, pady=(6, 0))
        ttk.Label(box2, text="Hz").grid(row=1, column=2, sticky="e", pady=(6, 0))
        ttk.Label(box2, text="发送频率").grid(row=1, column=3, sticky="e", pady=(6, 0))
        ttk.Spinbox(box2, from_=10, to=240, increment=10, width=6,
                    textvariable=self._var("sim_hz", "int", 60)).grid(row=1, column=4, sticky="w", padx=6, pady=(6, 0))
        ttk.Label(box2, text="Hz").grid(row=1, column=5, sticky="w", pady=(6, 0))

        ttk.Checkbutton(box2, text="模拟眨眼", variable=self._var("sim_blink", "bool", True)).grid(
            row=2, column=0, columnspan=2, sticky="w", pady=(6, 0))
        ttk.Label(box2, text="眨眼周期").grid(row=2, column=2, sticky="e", pady=(6, 0))
        ttk.Spinbox(box2, from_=0.5, to=20.0, increment=0.5, width=6,
                    textvariable=self._var("sim_blink_period", "double", 4.0)).grid(
            row=2, column=3, sticky="w", padx=6, pady=(6, 0))
        ttk.Label(box2, text="秒").grid(row=2, column=4, sticky="w", pady=(6, 0))

        row = ttk.Frame(box2)
        row.grid(row=3, column=0, columnspan=6, sticky="w", pady=(10, 0))
        self.btn_sim_start = ttk.Button(row, text="开始模拟", command=self.start_sim)
        self.btn_sim_start.pack(side="left")
        self.btn_sim_stop = ttk.Button(row, text="停止模拟", command=self.stop_sim, state="disabled")
        self.btn_sim_stop.pack(side="left", padx=6)
        self.lbl_sim = ttk.Label(row, text="未运行", style="Hint.TLabel")
        self.lbl_sim.pack(side="left", padx=10)

        box3 = ttk.LabelFrame(frm, text="手动控制（模式选 manual 时生效）", padding=8)
        box3.grid(row=2, column=0, sticky="ew", pady=(10, 0))
        box3.columnconfigure(1, weight=1)

        ttk.Label(box3, text="俯仰（上负下正）").grid(row=0, column=0, sticky="w")
        ttk.Scale(box3, from_=-45, to=45, orient="horizontal",
                  variable=self._var("man_pitch", "double", 0.0),
                  command=lambda _v: self._manual_changed()).grid(row=0, column=1, sticky="ew", padx=8)
        self.lbl_man_p = ttk.Label(box3, text="0.0°", width=7)
        self.lbl_man_p.grid(row=0, column=2, sticky="w")

        ttk.Label(box3, text="偏航（左负右正）").grid(row=1, column=0, sticky="w", pady=(6, 0))
        ttk.Scale(box3, from_=-45, to=45, orient="horizontal",
                  variable=self._var("man_yaw", "double", 0.0),
                  command=lambda _v: self._manual_changed()).grid(row=1, column=1, sticky="ew", padx=8, pady=(6, 0))
        self.lbl_man_y = ttk.Label(box3, text="0.0°", width=7)
        self.lbl_man_y.grid(row=1, column=2, sticky="w", pady=(6, 0))

        ttk.Label(box3, text="闭眼").grid(row=2, column=0, sticky="w", pady=(6, 0))
        ttk.Scale(box3, from_=0, to=1, orient="horizontal",
                  variable=self._var("man_closed", "double", 0.0),
                  command=lambda _v: self._manual_changed()).grid(row=2, column=1, sticky="ew", padx=8, pady=(6, 0))
        self.lbl_man_c = ttk.Label(box3, text="0.00", width=7)
        self.lbl_man_c.grid(row=2, column=2, sticky="w", pady=(6, 0))

        frm.rowconfigure(3, weight=1)

    # -- 页 4 -----------------------------------------------------------
    def _build_log(self, frm: ttk.Frame) -> None:
        frm.columnconfigure(0, weight=1)
        frm.rowconfigure(0, weight=1)
        self.txt = tk.Text(frm, height=20, wrap="none", state="disabled",
                           font=("Consolas", 9), background="#fbfbfb")
        self.txt.grid(row=0, column=0, sticky="nsew")
        sb = ttk.Scrollbar(frm, orient="vertical", command=self.txt.yview)
        sb.grid(row=0, column=1, sticky="ns")
        self.txt.configure(yscrollcommand=sb.set)

        row = ttk.Frame(frm)
        row.grid(row=1, column=0, columnspan=2, sticky="ew", pady=(6, 0))
        ttk.Button(row, text="清空", command=self._clear_log).pack(side="left")
        ttk.Button(row, text="打开数据目录", command=lambda: self._open_dir(".")).pack(side="left", padx=6)
        ttk.Button(row, text="复制共享内存名", command=self._copy_shm).pack(side="left")

    # ==================================================================
    # 配置 <-> 控件
    # ==================================================================
    def _load_vars(self) -> None:
        c = self.cfg
        setv = lambda key, val: self.v[key].set(val) if key in self.v else None
        setv("in_host", c.get("input", "host", "0.0.0.0"))
        setv("in_port", int(c.get("input", "port", 9003)))
        setv("fwd_on", bool(c.get("forward", "enabled", True)))
        setv("fwd_host", c.get("forward", "host", "127.0.0.1"))
        setv("fwd_port", int(c.get("forward", "port", 9000)))

        setv("out_on", bool(c.get("output", "enabled", True)))
        setv("out_hz", int(c.get("output", "hz", 90)))
        setv("out_timeout", int(c.get("output", "timeout_ms", 800)))
        setv("out_open", bool(c.get("output", "openness", True)))

        setv("flt_mode", c.get("filter", "mode", "oneeuro"))
        setv("flt_alpha", float(c.get("filter", "alpha", 0.55)))
        setv("flt_cut", float(c.get("filter", "min_cutoff", 1.2)))
        setv("flt_beta", float(c.get("filter", "beta", 0.03)))

        setv("tr_gain", float(c.get("transform", "gain", 1.0)))
        setv("tr_max", float(c.get("transform", "max_deg", 60.0)))
        setv("tr_inv_p", bool(c.get("transform", "invert_pitch", False)))
        setv("tr_inv_y", bool(c.get("transform", "invert_yaw", False)))
        setv("tr_swap", bool(c.get("transform", "swap_eyes", False)))
        setv("tr_off_p", float(c.get("transform", "pitch_offset", 0.0)))
        setv("tr_off_y", float(c.get("transform", "yaw_offset", 0.0)))
        setv("ui_details", bool(c.get("ui", "show_details", False)))

        setv("sim_host", c.get("simulator", "host", "127.0.0.1"))
        setv("sim_port", int(c.get("simulator", "port", 9003)))
        setv("sim_mode", c.get("simulator", "mode", "sine"))
        setv("sim_amp", float(c.get("simulator", "amplitude", 18.0)))
        setv("sim_freq", float(c.get("simulator", "freq", 0.25)))
        setv("sim_hz", int(c.get("simulator", "hz", 60)))
        setv("sim_blink", bool(c.get("simulator", "blink", True)))
        setv("sim_blink_period", float(c.get("simulator", "blink_period", 4.0)))

        self._manual_changed()

    def _num(self, key: str, default: float, kind=float):
        try:
            return kind(self.v[key].get())
        except (KeyError, tk.TclError, ValueError):
            return default

    def collect(self) -> Config:
        data: Dict[str, Any] = {
            "input": {"host": str(self.v["in_host"].get()).strip() or "0.0.0.0",
                      "port": self._num("in_port", 9003, int)},
            "forward": {"enabled": bool(self.v["fwd_on"].get()),
                        "host": str(self.v["fwd_host"].get()).strip() or "127.0.0.1",
                        "port": self._num("fwd_port", 9000, int)},
            "output": {"hz": self._num("out_hz", 90, int),
                       "timeout_ms": self._num("out_timeout", 800, int),
                       "enabled": bool(self.v["out_on"].get()),
                       "openness": bool(self.v["out_open"].get())},
            "filter": {"mode": str(self.v["flt_mode"].get()) or "oneeuro",
                       "alpha": self._num("flt_alpha", 0.55),
                       "min_cutoff": self._num("flt_cut", 1.2),
                       "beta": self._num("flt_beta", 0.03)},
            "transform": {"gain": self._num("tr_gain", 1.0),
                          "max_deg": self._num("tr_max", 60.0),
                          "invert_pitch": bool(self.v["tr_inv_p"].get()),
                          "invert_yaw": bool(self.v["tr_inv_y"].get()),
                          "swap_eyes": bool(self.v["tr_swap"].get()),
                          "pitch_offset": self._num("tr_off_p", 0.0),
                          "yaw_offset": self._num("tr_off_y", 0.0),
                          "ipd_mm": float(self.cfg.get("transform", "ipd_mm", 64.0))},
            "mapping": {"custom": list(self.cfg.get("mapping", "custom", []))},
            "ui": {"show_details": bool(self.v["ui_details"].get()),
                   "lang": i18n.get_lang()},
            "simulator": {"mode": str(self.v["sim_mode"].get()) or "sine",
                          "amplitude": self._num("sim_amp", 18.0),
                          "freq": self._num("sim_freq", 0.25),
                          "hz": self._num("sim_hz", 60, int),
                          "blink": bool(self.v["sim_blink"].get()),
                          "blink_period": self._num("sim_blink_period", 4.0),
                          "host": str(self.v["sim_host"].get()).strip() or "127.0.0.1",
                          "port": self._num("sim_port", 9003, int),
                          "autostart": bool(self.cfg.get("simulator", "autostart", False))},
            "ui": {"autostart": bool(self.cfg.get("ui", "autostart", False))},
        }
        return Config(data, self.cfg.path)

    # ==================================================================
    # 动作
    # ==================================================================
    def save_config(self) -> None:
        try:
            self.cfg = self.collect()
            path = self.cfg.save()
            self.log(fmt("cfg_saved", path=path))
            if self.bridge:
                self.bridge.apply_config(self.cfg)
        except OSError as exc:
            messagebox.showerror(APP_NAME, fmt("cfg_failed", exc=exc))

    def start_bridge(self) -> None:
        if self.bridge and self.bridge.running:
            return
        self.cfg = self.collect()
        try:
            self.bridge = Bridge(self.cfg, log=self.log)
            self.bridge.start()
        except OSError:
            self.bridge = None
            self._update_buttons()
            return
        self._update_buttons()

    def stop_bridge(self) -> None:
        if self.bridge:
            self.bridge.stop()
        self._update_buttons()

    def start_sim(self) -> None:
        self.cfg = self.collect()
        sim_cfg = self.cfg.get("simulator")
        self.sim.stop()
        self.sim = GazeSimulator(str(sim_cfg.get("host", "127.0.0.1")),
                                 int(sim_cfg.get("port", 9003)), log=self.log)
        self.sim.mode = str(sim_cfg.get("mode", "sine"))
        self.sim.amplitude = float(sim_cfg.get("amplitude", 18.0))
        self.sim.freq = float(sim_cfg.get("freq", 0.25))
        self.sim.hz = float(sim_cfg.get("hz", 60))
        self.sim.blink = bool(sim_cfg.get("blink", True))
        self.sim.blink_period = float(sim_cfg.get("blink_period", 4.0))
        self.sim.start()
        self._manual_changed()
        self.btn_sim_start.configure(state="disabled")
        self.btn_sim_stop.configure(state="normal")
        self.lbl_sim.configure(text=fmt("sim_running", host=self.sim.host, port=self.sim.port))

    def stop_sim(self) -> None:
        self.sim.stop()
        self.btn_sim_start.configure(state="normal")
        self.btn_sim_stop.configure(state="disabled")
        self.lbl_sim.configure(text=tr("未运行"))

    def _zero_offsets(self) -> None:
        """以当前注视方向为零点（吸收设备的中立位偏移）。"""
        if not self.bridge or not self.bridge.running:
            self.log(fmt("zero_need_bridge"))
            return
        snap = self.bridge.snapshot()
        if not snap.get("have_center"):
            self.log(fmt("zero_no_data"))
            return
        gain = self._num("tr_gain", 1.0)
        p_off = round(-float(snap.get("center_pitch", 0.0)) * gain, 1)
        y_off = round(-float(snap.get("center_yaw", 0.0)) * gain, 1)
        self.v["tr_off_p"].set(p_off)
        self.v["tr_off_y"].set(y_off)
        self.log(fmt("zero_done", p=p_off, y=y_off))

    def _manual_changed(self) -> None:
        if not hasattr(self, "lbl_man_p"):
            return
        p = self._num("man_pitch", 0.0)
        y = self._num("man_yaw", 0.0)
        c = self._num("man_closed", 0.0)
        self.sim.manual_pitch = p
        self.sim.manual_yaw = y
        self.sim.manual_closed = c
        self.lbl_man_p.configure(text=f"{p:+.1f}°")
        self.lbl_man_y.configure(text=f"{y:+.1f}°")
        self.lbl_man_c.configure(text=f"{c:.2f}")

    def _update_buttons(self) -> None:
        running = bool(self.bridge and self.bridge.running)
        self.btn_start.configure(state="disabled" if running else "normal")
        self.btn_stop.configure(state="normal" if running else "disabled")

    def _clear_log(self) -> None:
        self.txt.configure(state="normal")
        self.txt.delete("1.0", "end")
        self.txt.configure(state="disabled")

    def _copy_shm(self) -> None:
        self.root.clipboard_clear()
        self.root.clipboard_append("Local\\OSC2GazeShm_v1")
        self.log(fmt("copy_ok"))

    def _register_layer(self) -> None:
        """跑 openxr_layer/register_layer.bat：写 HKLM 64/32 两份并把本层放到层链最后（会弹 UAC）。"""
        bat = os.path.join(ROOT_DIR, "openxr_layer", "register_layer.bat")
        if not os.path.isfile(bat):
            self.log(fmt("dir_missing", path=bat))
            return
        try:
            env = dict(os.environ, OSC2GAZE_NOPAUSE="1")
            subprocess.Popen(["cmd", "/c", bat], cwd=os.path.dirname(bat), env=env)
            self.log(fmt("layer_reg_hint"))
        except OSError as exc:
            self.log(fmt("open_dir_fail", exc=exc))

    def _open_dir(self, sub: str) -> None:
        path = os.path.join(ROOT_DIR, sub) if sub != "." else BASE_DIR
        path = os.path.abspath(path)
        if not os.path.isdir(path):
            messagebox.showinfo(APP_NAME, fmt("dir_missing", path=path))
            return
        try:
            os.startfile(path)  # type: ignore[attr-defined]
        except OSError as exc:
            messagebox.showerror(APP_NAME, fmt("open_dir_fail", exc=exc))

    # ==================================================================
    # 定时刷新
    # ==================================================================
    def _pump(self) -> None:
        lines = []
        while True:
            try:
                lines.append(self.log_q.get_nowait())
            except queue.Empty:
                break
        if lines:
            self.txt.configure(state="normal")
            for line in lines:
                self.txt.insert("end", line + "\n")
            if int(self.txt.index("end-1c").split(".")[0]) > 800:
                self.txt.delete("1.0", "200.0")
            self.txt.see("end")
            self.txt.configure(state="disabled")

        self._tick_count += 1
        self._refresh_status(every_second=(self._tick_count % 5 == 0))
        self.root.after(200, self._pump)

    def _refresh_status(self, every_second: bool) -> None:
        if not self.bridge or not self.bridge.running:
            self.lbl_status.configure(text=fmt("status_stopped"), style="Hint.TLabel")
            return
        snap = self.bridge.snapshot()
        stats = snap.get("stats", {})
        fresh = snap.get("have_center") and snap.get("age_ms", 1e9) < float(
            self.cfg.get("output", "timeout_ms", 800))
        mark = fmt("mark_ok") if fresh else fmt("mark_none")
        if not bool(self.v["ui_details"].get()):
            self.lbl_status.configure(
                text=fmt("status_short", rate=stats.get("rate", 0)),
                style="Ok.TLabel" if fresh else "Hint.TLabel")
            return

        self.lbl_status.configure(
            text=fmt("status_full",
                     mark=mark,
                     rate=stats.get("rate", 0),
                     fwd=stats.get("forwarded", 0),
                     unk=stats.get("ignored", 0),
                     lo=snap.get("left_open", 1.0) * 100,
                     ro=snap.get("right_open", 1.0) * 100,
                     faces=snap.get("face_params", 0),
                     pitch=snap.get("center_pitch", 0.0),
                     yaw=snap.get("center_yaw", 0.0)),
            style="Ok.TLabel" if fresh else "Hint.TLabel")

        if every_second:
            r = self.bridge.readers()
            xr = tr("已连接") if r["xr_age_ms"] < 2000 else (tr("曾连接") if r["xr_frames"] else tr("未连接"))
            drv = tr("已连接") if r["drv_age_ms"] < 2000 else (tr("曾连接") if r["drv_frames"] else tr("未连接"))
            self.lbl_readers.configure(
                text=f"OpenXR {xr} ({r['xr_frames']}) / SteamVR {drv} ({r['drv_frames']})"
                if i18n.get_lang() == i18n.EN else
                fmt("heartbeat", xr=f"OpenXR {xr}（{r['xr_frames']} 帧） / "
                                    f"SteamVR {drv}（{r['drv_frames']} 帧）"))

            st = openxr_layer_status()
            if st["both"] and st["last64"] and st["last32"]:
                self.lbl_xr_state.configure(
                    text=fmt("layer_ok_both", p64=st["hklm64_count"], p32=st["hklm32_count"]),
                    style="Ok.TLabel")
            elif st["ours64"] is not None and not st["both"]:
                self.lbl_xr_state.configure(text=fmt("layer_only64"), style="Hint.TLabel")
            elif st["ours64"] is not None or st["ours32"] is not None:
                self.lbl_xr_state.configure(
                    text=fmt("layer_not_last",
                             p64=(st["ours64"] + 1) if st["ours64"] is not None else 0,
                             t64=st["hklm64_count"],
                             p32=(st["ours32"] + 1) if st["ours32"] is not None else 0,
                             t32=st["hklm32_count"]),
                    style="Hint.TLabel")
            elif st["ours_hkcu"] is not None:
                self.lbl_xr_state.configure(text=fmt("layer_hkcu_only"), style="Bad.TLabel")
            else:
                self.lbl_xr_state.configure(text=fmt("layer_missing"), style="Bad.TLabel")
            drivers = steamvr_driver_registered()
            self.lbl_drv_state.configure(
                text=fmt("driver_ok", extra=drivers[0]) if drivers else fmt("driver_missing"),
                style="Ok.TLabel" if drivers else "Bad.TLabel")

    # ==================================================================
    def on_close(self) -> None:
        try:
            self.sim.stop()
        except Exception:
            pass
        if self.bridge:
            try:
                self.bridge.close()
            except Exception:
                pass
        self.root.destroy()

    def run(self) -> None:
        self.root.mainloop()


def run(cfg: Optional[Config] = None) -> None:
    App(cfg or Config.load()).run()
