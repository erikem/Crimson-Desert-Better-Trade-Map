"""Interactive filters for the map's native BUY and SELL quotes."""

import ctypes as ct
from ctypes import wintypes as wt
import _tkinter
import time
import tkinter as tk
from tkinter import font, ttk

import probe_runtime as runtime


BACKGROUND = "#24211c"
CONTROL = "#342e25"
TEXT = "#f4ead4"
MUTED = "#c8bba3"
ACCENT = "#e4be77"
SCROLLBAR_WIDTH = 14
DIRECTION_WIDTH = 68
GWLP_HWNDPARENT = -8
SW_HIDE = 0
SW_SHOWNOACTIVATE = 4
SWP_NOSIZE = 0x0001
SWP_NOMOVE = 0x0002
SWP_NOZORDER = 0x0004
SWP_NOACTIVATE = 0x0010
SWP_NOOWNERZORDER = 0x0200
SWP_DEFERERASE = 0x2000
GEOMETRY_FLAGS = SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_DEFERERASE
QS_ALLINPUT = 0x04FF
SM_XVIRTUALSCREEN = 76
SM_YVIRTUALSCREEN = 77


class TradeFilterPanel:
    def __init__(self, catalog, icons, game_window):
        from PIL import Image, ImageDraw, ImageTk

        self.window = tk.Tk()
        self.window.withdraw()
        self.window.overrideredirect(True)
        self.window.attributes("-topmost", True)
        self.window.configure(background=BACKGROUND, highlightbackground="#897144", highlightthickness=1)
        self.window.title("Trade Filters")
        self.foreground = runtime.win32_function("user32", "GetForegroundWindow", wt.HWND)
        self.set_foreground = runtime.win32_function("user32", "SetForegroundWindow", wt.BOOL, wt.HWND)
        self.get_ancestor = runtime.win32_function("user32", "GetAncestor", wt.HWND, wt.HWND, wt.UINT)
        self.show_window = runtime.win32_function("user32", "ShowWindowAsync", wt.BOOL, wt.HWND, ct.c_int)
        self.is_window_visible = runtime.win32_function("user32", "IsWindowVisible", wt.BOOL, wt.HWND)
        self.get_window_rect = runtime.win32_function("user32", "GetWindowRect", wt.BOOL,
                                                       wt.HWND, ct.POINTER(wt.RECT))
        self.get_system_metrics = runtime.win32_function("user32", "GetSystemMetrics", ct.c_int, ct.c_int)
        self.set_position = runtime.win32_function("user32", "SetWindowPos", wt.BOOL, wt.HWND, wt.HWND,
                                                   ct.c_int, ct.c_int, ct.c_int, ct.c_int, wt.UINT)
        self.wait_messages = runtime.win32_function("user32", "MsgWaitForMultipleObjectsEx", wt.DWORD,
                                                     wt.DWORD, ct.POINTER(wt.HANDLE), wt.DWORD, wt.DWORD, wt.DWORD)
        self.get_pointer = runtime.win32_function("user32", "GetCursorPos", wt.BOOL, ct.POINTER(wt.POINT))
        self.set_window_owner = runtime.win32_function("user32", "SetWindowLongPtrW", ct.c_ssize_t,
                                                       wt.HWND, ct.c_int, ct.c_ssize_t)
        self.game_window = game_window
        self.visible = False
        self.mapped = False
        self.parked = False
        self.origin = None
        self.offset = (24, 80)
        self.selected = frozenset()
        self.catalog = catalog
        self.goods = sorted(catalog, key=lambda item: catalog[item][0].casefold())
        self.goods_font = font.nametofont("TkDefaultFont", self.window)
        self.row_height = max(46, self.goods_font.metrics("linespace") + 6)
        self.goods_width = 0
        self.visible_goods = []
        self.checks = {}
        self.hot_cell = (0, 1)
        self.moving = False
        self.resizing = False
        self.images = {item: ImageTk.PhotoImage(image, master=self.window) for item, image in icons.items()}
        self.check_images = {}
        for state, border in (("off", MUTED), ("on", ACCENT), ("disabled", "#5c5345")):
            image = Image.new("RGBA", (24, 24))
            draw = ImageDraw.Draw(image)
            draw.rounded_rectangle((1, 1, 22, 22), radius=4, outline=border, width=2,
                                   fill=ACCENT if state == "on" else CONTROL)
            if state == "on":
                draw.line(((6, 12), (10, 16), (17, 8)), fill=BACKGROUND, width=3, joint="curve")
            self.check_images[state] = ImageTk.PhotoImage(image, master=self.window)
        self.search = tk.StringVar(master=self.window)
        self.summary = tk.StringVar(master=self.window)

        header = self.frame(self.window)
        header.pack(fill="x", padx=12, pady=9)
        title = self.label(header, "Trade Filters", font=("Georgia", 15), anchor="w", cursor="fleur")
        title.pack(side="left", fill="x", expand=True)
        for widget in (header, title):
            widget.bind("<ButtonPress-1>", self.begin_move)
            widget.bind("<ButtonRelease-1>", self.end_move)
        self.collapse = self.button(header, "−", self.toggle)
        self.collapse.pack(side="right")

        self.body = self.frame(self.window)
        self.body.pack(fill="both", expand=True, padx=12, pady=(0, 10))
        self.label(self.body, "Select from cargo", color=ACCENT).pack(anchor="w")
        for vehicle in ("Wagon", "Horse", "Camp storage"):
            source = self.frame(self.body)
            source.pack(fill="x", pady=2)
            self.label(source, vehicle).pack(side="left")
            for direction in ("Both", "SELL", "BUY"):
                self.button(source, direction, None, state="disabled").pack(side="right", padx=(3, 0))
        self.label(self.body, "Cargo data unavailable in this build", color=MUTED).pack(anchor="w", pady=(2, 8))

        self.label(self.body, "Find a trade good", color=MUTED).pack(anchor="w")
        search = tk.Entry(self.body, textvariable=self.search, bg=CONTROL, fg=TEXT, insertbackground=TEXT,
                          relief="flat", font=("Segoe UI", 11))
        search.pack(fill="x", ipady=5, pady=(2, 6))
        listing = self.frame(self.body)
        listing.pack(fill="both", expand=True)
        listing.grid_columnconfigure(0, weight=1)
        listing.grid_rowconfigure(1, weight=1)
        list_header = self.frame(listing)
        list_header.grid(row=0, column=0, sticky="ew")
        self.set_columns(list_header)
        self.label(list_header, "Trade good", color=MUTED, anchor="w").grid(row=0, column=0, sticky="ew")
        self.label(list_header, "BUY", color=MUTED).grid(row=0, column=1)
        self.label(list_header, "SELL", color=MUTED).grid(row=0, column=2)
        self.canvas = tk.Canvas(listing, background=BACKGROUND, height=290, highlightthickness=0,
                                yscrollincrement=self.row_height, takefocus=True)
        style = ttk.Style(self.window)
        style.theme_use("clam")
        style.layout("Trade.Vertical.TScrollbar", [("Vertical.Scrollbar.trough", {
            "sticky": "ns", "children": [("Vertical.Scrollbar.thumb", {"expand": "1", "sticky": "nswe"})]
        })])
        style.configure("Trade.Vertical.TScrollbar", troughcolor=CONTROL, background="#9a7c4d",
                        bordercolor=CONTROL, lightcolor="#9a7c4d", darkcolor="#9a7c4d", width=SCROLLBAR_WIDTH)
        style.map("Trade.Vertical.TScrollbar", background=[("pressed", ACCENT), ("active", "#c6a36a")])
        scrollbar = ttk.Scrollbar(listing, orient="vertical", command=self.canvas.yview,
                                  style="Trade.Vertical.TScrollbar")
        scrollbar.grid(row=1, column=1, sticky="ns")
        self.canvas.grid(row=1, column=0, sticky="nsew")
        self.canvas.configure(yscrollcommand=scrollbar.set)
        self.canvas.bind("<Configure>", self.align_checks)
        self.canvas.bind("<Button-1>", self.click_check)
        self.canvas.bind("<FocusIn>", lambda _: self.draw_cursor())
        self.canvas.bind("<FocusOut>", lambda _: self.canvas.itemconfigure(self.cursor, state="hidden"))
        for key in ("Up", "Down", "Left", "Right", "space"):
            self.canvas.bind(f"<{key}>", self.use_keyboard)
        self.window.bind("<MouseWheel>", self.scroll)
        self.cursor = self.canvas.create_rectangle(0, 0, 0, 0, outline=MUTED, state="hidden")

        footer = self.frame(self.body)
        footer.pack(fill="x", pady=(8, 0))
        self.label(footer, "", color=MUTED, textvariable=self.summary).pack(side="left")
        grip = tk.Label(footer, text="◢", fg=MUTED, bg=BACKGROUND, cursor="size_nw_se")
        grip.pack(side="right", anchor="s", padx=(6, 0))
        grip.bind("<ButtonPress-1>", self.begin_resize)
        grip.bind("<ButtonRelease-1>", self.end_resize)
        self.button(footer, "Clear all", self.clear).pack(side="right")
        self.search.trace_add("write", self.filter_rows)
        self.filter_rows()
        self.update_summary()
        self.window.update_idletasks()
        name_width = max(self.goods_font.measure(name) for name, _ in catalog.values())
        list_width = 56 + name_width + 2 * DIRECTION_WIDTH + scrollbar.winfo_reqwidth()
        self.minimum = (max(370, list_width + 26, footer.winfo_reqwidth() + 26),
                        self.window.winfo_reqheight() - 170)
        self.expanded_size = (max(500, self.minimum[0]), self.window.winfo_reqheight())
        self.collapsed_height = header.winfo_reqheight() + 20
        self.window.minsize(*self.minimum)
        self.window.geometry("%dx%d" % self.expanded_size)
        self.hwnd = self.get_ancestor(self.window.winfo_id(), 2)
        self.set_owner(game_window)

    def set_owner(self, owner):
        ct.set_last_error(0)
        if not self.set_window_owner(self.hwnd, GWLP_HWNDPARENT, owner) and ct.get_last_error():
            raise ct.WinError(ct.get_last_error())

    @staticmethod
    def set_columns(widget):
        widget.grid_columnconfigure(0, weight=1)
        widget.grid_columnconfigure((1, 2), minsize=DIRECTION_WIDTH, uniform="direction")

    @staticmethod
    def frame(parent):
        return tk.Frame(parent, background=BACKGROUND)

    @staticmethod
    def label(parent, value, color=TEXT, **options):
        return tk.Label(parent, text=value, background=BACKGROUND, foreground=color, **options)

    @staticmethod
    def button(parent, value, command, **options):
        return tk.Button(parent, text=value, command=command, background=CONTROL, foreground=TEXT,
                         activebackground="#51432d", activeforeground=TEXT, disabledforeground="#9b8d77",
                         relief="flat", padx=7, pady=3, **options)

    def filter_rows(self, *_):
        query = self.search.get().strip().casefold()
        self.visible_goods = [item for item in self.goods if query in self.catalog[item][0].casefold()]
        self.canvas.delete("goods")
        self.checks.clear()
        self.hot_cell = (0, 1)
        for row, item in enumerate(self.visible_goods):
            y = row * self.row_height + self.row_height // 2
            self.canvas.create_image(22, y, image=self.images[item], tags="goods")
            self.canvas.create_text(54, y, text=self.catalog[item][0], fill=TEXT, font=self.goods_font,
                                    anchor="w", tags="goods")
            for side in (1, 0):
                check = self.canvas.create_image(self.check_x(side), y, image=self.check_image(item, side),
                                                 tags=("goods", "checks"))
                self.checks[item, side] = check
        if not self.visible_goods:
            self.canvas.create_text(2, self.row_height // 2, text="No matching goods", fill=MUTED,
                                    font=self.goods_font, anchor="w", tags="goods")
        self.canvas.configure(scrollregion=(0, 0, 1, max(1, len(self.visible_goods)) * self.row_height))
        self.canvas.yview_moveto(0)
        self.draw_cursor()

    def check_x(self, side):
        return self.goods_width - (side * DIRECTION_WIDTH + DIRECTION_WIDTH // 2)

    def align_checks(self, event):
        if event.width != self.goods_width:
            self.canvas.move("checks", event.width - self.goods_width, 0)
            self.goods_width = event.width
            self.draw_cursor()

    def check_image(self, item, side):
        if side not in self.catalog[item][1]:
            return self.check_images["disabled"]
        return self.check_images["on" if (item, side) in self.selected else "off"]

    def click_check(self, event):
        row = int(self.canvas.canvasy(event.y)) // self.row_height
        for side in (1, 0):
            if 0 <= row < len(self.visible_goods) and abs(event.x - self.check_x(side)) <= 21:
                self.canvas.focus_set()
                self.hot_cell = (row, side)
                self.toggle_check(row, side)
                self.draw_cursor()
                break

    def toggle_check(self, row, side):
        item = self.visible_goods[row]
        if side in self.catalog[item][1]:
            key = (item, side)
            self.selected ^= {key}
            self.canvas.itemconfigure(self.checks[key], image=self.check_image(item, side))
            self.update_summary()

    def draw_cursor(self):
        if not self.visible_goods or self.canvas.focus_get() != self.canvas:
            self.canvas.itemconfigure(self.cursor, state="hidden")
            return
        row, side = self.hot_cell
        x = self.check_x(side)
        y = row * self.row_height + self.row_height // 2
        self.canvas.coords(self.cursor, x - 16, y - 16, x + 16, y + 16)
        self.canvas.tag_raise(self.cursor)
        self.canvas.itemconfigure(self.cursor, state="normal")

    def use_keyboard(self, event):
        if not self.visible_goods:
            return
        row, side = self.hot_cell
        match event.keysym:
            case "Up":
                row = max(0, row - 1)
            case "Down":
                row = min(len(self.visible_goods) - 1, row + 1)
            case "Left":
                side = 1
            case "Right":
                side = 0
            case "space":
                self.toggle_check(row, side)
        self.hot_cell = (row, side)
        first, last = self.canvas.yview()
        count = len(self.visible_goods)
        if row / count < first:
            self.canvas.yview_moveto(row / count)
        elif (row + 1) / count > last:
            self.canvas.yview_moveto(first + (row + 1) / count - last)
        self.draw_cursor()
        return "break"

    def scroll(self, event):
        if not self.body.winfo_ismapped():
            return
        top = self.canvas.winfo_rooty()
        if top <= event.y_root < top + self.canvas.winfo_height():
            self.canvas.yview_scroll(-1 if event.delta > 0 else 1, "units")
            return "break"

    def selection(self):
        return self.selected

    def update_summary(self):
        count = len({item for item, _ in self.selected})
        self.summary.set(f"{count} selected")

    def clear(self):
        previous, self.selected = self.selected, frozenset()
        for key in previous & self.checks.keys():
            self.canvas.itemconfigure(self.checks[key], image=self.check_images["off"])
        self.update_summary()

    def toggle(self):
        if self.body.winfo_manager():
            self.expanded_size = (self.window.winfo_width(), self.window.winfo_height())
            self.body.pack_forget()
            self.window.minsize(self.minimum[0], self.collapsed_height)
            self.window.geometry(f"{self.expanded_size[0]}x{self.collapsed_height}")
            self.collapse.configure(text="□")
        else:
            self.body.pack(fill="both", expand=True, padx=12, pady=(0, 10))
            self.window.minsize(*self.minimum)
            self.window.geometry("%dx%d" % self.expanded_size)
            self.collapse.configure(text="−")

    def begin_drag(self, event):
        self.drag_start = (event.x_root, event.y_root)
        self.drag_offset = self.offset
        self.drag_size = (self.window.winfo_width(), self.window.winfo_height())
        self.applied_size = self.drag_size
        # A cross-process owner joins the two Win32 input queues.
        self.set_owner(0)

    @property
    def interacting(self):
        return self.moving or self.resizing

    def begin_move(self, event):
        self.begin_drag(event)
        self.moving = True

    def move(self, event):
        self.move_to(event.x_root, event.y_root)

    def move_to(self, pointer_x, pointer_y):
        x, y = self.drag_start
        offset = (self.drag_offset[0] + pointer_x - x, self.drag_offset[1] + pointer_y - y)
        if offset != self.offset:
            self.offset = offset
            self.position()

    def end_move(self, event):
        if self.moving:
            self.move(event)
            self.finish_drag()

    def begin_resize(self, event):
        self.begin_drag(event)
        self.resizing = True

    def resize(self, event):
        self.resize_to(event.x_root, event.y_root)

    def resize_to(self, pointer_x, pointer_y):
        x, y = self.drag_start
        width = max(self.minimum[0], self.drag_size[0] + pointer_x - x)
        height = max(self.minimum[1], self.drag_size[1] + pointer_y - y)
        if (width, height) != self.applied_size:
            if not self.set_position(self.hwnd, None, 0, 0, width, height, GEOMETRY_FLAGS | SWP_NOMOVE):
                raise ct.WinError(ct.get_last_error())
            self.applied_size = width, height
            # Process Configure and the resulting layout before sampling another size.
            redraw_events = _tkinter.WINDOW_EVENTS | _tkinter.IDLE_EVENTS | _tkinter.DONT_WAIT
            deadline = time.perf_counter() + 0.012
            while self.window.dooneevent(redraw_events) and time.perf_counter() < deadline:
                pass

    def end_resize(self, event):
        if self.resizing:
            self.resize(event)
            self.finish_drag()

    def finish_drag(self):
        self.set_owner(self.game_window)
        self.moving = False
        self.resizing = False

    def position(self):
        x, y = self.origin
        flags = GEOMETRY_FLAGS | SWP_NOSIZE
        if not self.set_position(self.hwnd, None, x + self.offset[0], y + self.offset[1], 0, 0, flags):
            raise ct.WinError(ct.get_last_error())

    def has_focus(self, foreground):
        # Alt+Tab can activate the game's last active popup while it is parked.
        return bool(foreground and self.mapped and self.get_ancestor(foreground, 2) == self.hwnd)

    def show(self, origin):
        moved = origin != self.origin
        self.origin = origin
        if not self.visible:
            if not self.mapped:
                restore_game = self.foreground() == self.game_window
                self.window.deiconify()
                self.window.update_idletasks()
                self.position()
                self.mapped = True
                self.visible = True
                if restore_game and self.has_focus(self.foreground()):
                    self.set_foreground(self.game_window)
            else:
                self.position()
                if not self.parked or not self.is_window_visible(self.hwnd):
                    if not self.show_window(self.hwnd, SW_SHOWNOACTIVATE):
                        raise ct.WinError(ct.get_last_error())
                self.parked = False
            self.visible = True
        elif moved:
            self.position()
        elif not self.is_window_visible(self.hwnd):
            if not self.show_window(self.hwnd, SW_SHOWNOACTIVATE):
                raise ct.WinError(ct.get_last_error())

    def park(self):
        if self.visible:
            if self.interacting:
                self.finish_drag()
            bounds = wt.RECT()
            if not self.get_window_rect(self.hwnd, ct.byref(bounds)):
                raise ct.WinError(ct.get_last_error())
            # Keep the painted window mapped outside the desktop during Alt+Tab.
            x = self.get_system_metrics(SM_XVIRTUALSCREEN) - (bounds.right - bounds.left) - 64
            y = self.get_system_metrics(SM_YVIRTUALSCREEN)
            if not self.set_position(self.hwnd, None, x, y, 0, 0, GEOMETRY_FLAGS | SWP_NOSIZE):
                raise ct.WinError(ct.get_last_error())
            self.visible = False
            self.parked = True

    def hide(self):
        if self.visible or self.parked:
            if not self.show_window(self.hwnd, SW_HIDE):
                raise ct.WinError(ct.get_last_error())
            self.visible = False
            self.parked = False
            if self.interacting:
                self.finish_drag()

    def pump(self):
        deadline = time.perf_counter() + 0.003
        while self.window.dooneevent(_tkinter.DONT_WAIT) and time.perf_counter() < deadline:
            pass
        if self.interacting:
            point = wt.POINT()
            if not self.get_pointer(ct.byref(point)):
                raise ct.WinError(ct.get_last_error())
            if self.resizing:
                self.resize_to(point.x, point.y)
            else:
                self.move_to(point.x, point.y)

    def wait_for_input(self, milliseconds):
        if self.wait_messages(0, None, milliseconds, QS_ALLINPUT, 0) == 0xFFFFFFFF:
            raise ct.WinError(ct.get_last_error())

    def close(self):
        self.window.destroy()
