# -*- coding: utf-8 -*-
"""zfuse —— 文件夹快速压缩工具"""
import os, sys, time, json, threading, subprocess, tempfile, shutil
import tkinter as tk
from tkinter import ttk, filedialog, messagebox

CW = 0x08000000 if sys.platform == 'win32' else 0
ACCENT = '#0a84ff'
ACCENT_D = '#0066cc'
INK = '#1f2937'
MUT = '#6b7280'
GOOD = '#059669'
BAD = '#dc2626'
CARD = '#f7f8fa'
LINE = '#e3e6ea'

def base_dir():
    if getattr(sys, 'frozen', False):
        return os.path.dirname(sys.executable)
    return os.path.dirname(os.path.abspath(__file__))

HERE = base_dir()
ENG_DIR = os.path.join(HERE, '引擎')


def precomp_path():
    for p in (os.path.join(HERE, 'precomp.exe'),
              r'C:\WeChat-AI\_testdata\precomp\windows\precomp.exe'):
        if os.path.exists(p):
            return p
    return None


PRECOMP_CAND = ('.zip', '.apk', '.jar', '.gz', '.tgz', '.docx', '.xlsx', '.pptx', '.epub', '.swf')
ORDER = ['zfuse-core', 'zfuse-mid', 'zfuse-opt', 'lcmx', 'lcmxn_v3']

ENG_INFO = {
    'zfuse-core': ('极速模式', '多文件流水线，2.25 GB 约 2 秒。'),
    'zfuse-opt':  ('最高压缩快档', 'BT4 二叉树 + 价格驱动最优解析，压缩比超过 7-Zip，耗时约 90 秒。'),
    'zfuse-mid':  ('均衡模式', '体积更小，速度约为极速模式的 1/3。'),
    'lcmx':       ('高压缩模式', '上下文混合模型，压缩比更高，耗时数十分钟。'),
    'lcmxn_v3':   ('极限压缩',  '压缩比最高，耗时可达数小时，适合冷数据归档。'),
}


def engine_kind(name):
    n = name.lower()
    if n.startswith('zfuse-core') or n.startswith('zpack'):
        return 'zp'
    if n.startswith('zfuse-lz') or n.startswith('zfl'):
        return 'zp'
    if n.startswith('zfuse-opt'):
        return 'zp'
    if n.startswith('zfuse-mid') or n.startswith('zfuse'):
        return 'dir'
    if n.startswith(('lzcm', 'lcmx', 'lcmxn')):
        return 'cm'
    return 'lz'


def scan_engines():
    out = []
    if not os.path.isdir(ENG_DIR):
        return out
    names = [f for f in os.listdir(ENG_DIR) if f.lower().endswith('.exe')]
    names.sort(key=lambda f: (ORDER.index(os.path.splitext(f)[0].lower())
                              if os.path.splitext(f)[0].lower() in ORDER else 99,
                              f.lower()))
    for fn in names:
        b = os.path.splitext(fn)[0].lower()
        info = ENG_INFO.get(b, ('自定义引擎', '用户自行放入的压缩引擎。'))
        slow = b.startswith(('lcmx', 'lcmxn'))
        out.append((fn, engine_kind(fn), os.path.splitext(fn)[0], info, slow))
    return out


def human(n):
    if n >= 1 << 30:
        return '%.2f GB' % (n / (1 << 30))
    if n >= 1 << 20:
        return '%.1f MB' % (n / (1 << 20))
    if n >= 1 << 10:
        return '%.1f KB' % (n / (1 << 10))
    return '%d B' % n


class App:
    def __init__(self, root):
        self.root = root
        root.title('zfuse')
        root.geometry('760x820+60+20')
        root.minsize(720, 740)
        root.configure(bg='#eef1f5')

        self.busy = False
        self.t0 = None
        self.proc = None
        self.cancelled = False
        self.engines = scan_engines()
        self.stat = None          # (文件数, 总字节)

        st = ttk.Style()
        try:
            st.theme_use('clam')
        except Exception:
            pass
        st.configure('TFrame', background='#eef1f5')
        st.configure('Card.TFrame', background='white')
        st.configure('TLabel', background='white', foreground=INK,
                     font=('Microsoft YaHei UI', 10))
        st.configure('CardTitle.TLabel', background='white', foreground=MUT,
                     font=('Microsoft YaHei UI', 9))
        st.configure('Big.TLabel', background='white', foreground=ACCENT,
                     font=('Microsoft YaHei UI', 19, 'bold'))
        st.configure('Val.TLabel', background='white', foreground=INK,
                     font=('Microsoft YaHei UI', 17, 'bold'))
        st.configure('TButton', font=('Microsoft YaHei UI', 10))
        st.configure('Go.TButton', font=('Microsoft YaHei UI', 11, 'bold'))
        st.configure('TEntry', fieldbackground='white')
        st.configure('TCheckbutton', background='white')
        st.configure('TLabelframe', background='white')
        st.configure('TLabelframe.Label', background='white')
        st.configure('P.Horizontal.TProgressbar', background=ACCENT,
                     troughcolor='#e8eaed', bordercolor='#e8eaed',
                     lightcolor=ACCENT, darkcolor=ACCENT, thickness=12)

        # 顶栏
        hb = tk.Frame(root, bg=ACCENT, height=64)
        hb.pack(fill='x')
        hb.pack_propagate(False)
        tk.Label(hb, text='zfuse', bg=ACCENT, fg='white',
                 font=('Microsoft YaHei UI', 22, 'bold')).pack(side='left', padx=22)
        tk.Label(hb, text='文件夹极速无损压缩', bg=ACCENT, fg='#dbeafe',
                 font=('Microsoft YaHei UI', 11)).pack(side='left')
        self.v_state = tk.StringVar(value='就绪')
        tk.Label(hb, textvariable=self.v_state, bg=ACCENT, fg='white',
                 font=('Microsoft YaHei UI', 11)).pack(side='right', padx=22)

        body = tk.Frame(root, bg='#eef1f5')
        body.pack(fill='both', expand=True, padx=18, pady=14)

        # 输入卡
        c1 = tk.Frame(body, bg='white', highlightbackground=LINE, highlightthickness=1)
        c1.pack(fill='x', pady=(0, 12))
        inner = tk.Frame(c1, bg='white')
        inner.pack(fill='x', padx=18, pady=16)

        self.v_src = tk.StringVar()
        self.v_dst = tk.StringVar()
        r = tk.Frame(inner, bg='white'); r.pack(fill='x', pady=4)
        tk.Label(r, text='源路径', bg='white', fg=MUT, width=9, anchor='w',
                 font=('Microsoft YaHei UI', 10)).pack(side='left')
        ttk.Entry(r, textvariable=self.v_src).pack(side='left', fill='x', expand=True)
        ttk.Button(r, text='文件夹', width=7, command=self.pick_src).pack(side='left', padx=(6, 0))
        ttk.Button(r, text='文件', width=6, command=self.pick_file).pack(side='left', padx=(4, 0))

        r = tk.Frame(inner, bg='white'); r.pack(fill='x', pady=4)
        tk.Label(r, text='输出文件', bg='white', fg=MUT, width=9, anchor='w',
                 font=('Microsoft YaHei UI', 10)).pack(side='left')
        ttk.Entry(r, textvariable=self.v_dst).pack(side='left', fill='x', expand=True)
        ttk.Button(r, text='另存为…', command=self.pick_dst).pack(side='left', padx=(6, 0))

        r = tk.Frame(inner, bg='white'); r.pack(fill='x', pady=(6, 0))
        self.v_pre = tk.BooleanVar(value=False)
        tk.Checkbutton(r, text='启用 precomp 预处理（对 zip/gz 逐文件试算，较慢但对已压缩文件有效）',
                       variable=self.v_pre, bg='white', fg=MUT, anchor='w',
                       font=('Microsoft YaHei UI', 9)).pack(side='left')

        self.lbl_scan = tk.Label(inner, text='', bg='white', fg=GOOD,
                                 font=('Microsoft YaHei UI', 9), anchor='w')
        self.lbl_scan.pack(fill='x', pady=(6, 0))
        self.v_src.trace_add('write', lambda *a: self.scan_async())

        # 引擎卡
        c2 = tk.Frame(body, bg='white', highlightbackground=LINE, highlightthickness=1)
        c2.pack(fill='x', pady=(0, 12))
        in2 = tk.Frame(c2, bg='white')
        in2.pack(fill='x', padx=18, pady=16)

        r = tk.Frame(in2, bg='white'); r.pack(fill='x')
        tk.Label(r, text='压缩引擎', bg='white', fg=MUT, width=9, anchor='w',
                 font=('Microsoft YaHei UI', 10)).pack(side='left')
        self.v_eng = tk.StringVar(value=self.engines[0][2] if self.engines else '')
        self.cb = ttk.Combobox(r, values=[e[2] for e in self.engines], width=18,
                               textvariable=self.v_eng, state='readonly')
        self.cb.pack(side='left')
        self.cb.bind('<<ComboboxSelected>>', lambda e: self.update_engine())
        tk.Label(r, text='线程', bg='white', fg=MUT,
                 font=('Microsoft YaHei UI', 10)).pack(side='left', padx=(24, 4))
        self.v_thr = tk.IntVar(value=8)
        ttk.Spinbox(r, from_=1, to=64, width=5, textvariable=self.v_thr).pack(side='left')

        self.lbl_warn = tk.Label(r, text='', bg='white', fg=BAD,
                                 font=('Microsoft YaHei UI', 9))
        self.lbl_warn.pack(side='left', padx=(16, 0))

        # 操作卡
        c3 = tk.Frame(body, bg='white', highlightbackground=LINE, highlightthickness=1)
        c3.pack(fill='x', pady=(0, 12))
        in3 = tk.Frame(c3, bg='white')
        in3.pack(fill='x', padx=18, pady=14)

        r = tk.Frame(in3, bg='white'); r.pack(fill='x')
        self.btn_c = tk.Button(r, text='开始压缩', command=self.do_compress,
                               bg=ACCENT, fg='white', activebackground=ACCENT_D,
                               activeforeground='white', relief='flat', bd=0,
                               font=('Microsoft YaHei UI', 11, 'bold'),
                               width=13, cursor='hand2')
        self.btn_c.pack(side='left', ipady=7)
        self.btn_d = tk.Button(r, text='解压', command=self.do_decompress,
                               bg='#e8eaed', fg=INK, activebackground='#d8dbe0',
                               relief='flat', bd=0,
                               font=('Microsoft YaHei UI', 11), width=9, cursor='hand2')
        self.btn_d.pack(side='left', padx=8, ipady=7)
        self.btn_x = tk.Button(r, text='停止', command=self.do_cancel,
                               bg='#e8eaed', fg='#c0c4c9', activebackground='#fecaca',
                               relief='flat', bd=0, state='disabled',
                               font=('Microsoft YaHei UI', 11), width=7)
        self.btn_x.pack(side='left', padx=(0, 8), ipady=7)
        self.btn_x.configure(state='disabled')

        self.v_time = tk.StringVar(value='0.00 s')
        tk.Label(r, textvariable=self.v_time, bg='white', fg=ACCENT,
                 font=('Consolas', 20, 'bold')).pack(side='right')

        pr = tk.Frame(in3, bg='white'); pr.pack(fill='x', pady=(12, 0))
        self.pb = ttk.Progressbar(pr, mode='determinate', maximum=100, length=100,
                                  style='P.Horizontal.TProgressbar')
        self.pb.pack(side='left', fill='x', expand=True)
        self.v_pct = tk.StringVar(value='')
        tk.Label(pr, textvariable=self.v_pct, bg='white', fg=MUT, width=6,
                 font=('Microsoft YaHei UI', 9)).pack(side='left', padx=(8, 0))

        # 结果仪表盘
        c4 = tk.Frame(body, bg='white', highlightbackground=LINE, highlightthickness=1)
        c4.pack(fill='x', pady=(0, 12))
        in4 = tk.Frame(c4, bg='white')
        in4.pack(fill='x', padx=8, pady=14)
        self.cells = {}
        defs = [('orig', '原始大小'), ('out', '压缩后'), ('ratio', '压缩比'),
                ('save', '节省'), ('speed', '速度'), ('time', '耗时')]
        for i in range(3):
            in4.grid_columnconfigure(i, weight=1)
        for i, (k, title) in enumerate(defs):
            cell = tk.Frame(in4, bg='white')
            cell.grid(row=i // 3, column=i % 3, sticky='nsew', padx=8, pady=6)
            tk.Label(cell, text=title, bg='white', fg=MUT,
                     font=('Microsoft YaHei UI', 9)).pack(anchor='center')
            v = tk.StringVar(value='—')
            tk.Label(cell, textvariable=v, bg='white', fg=INK,
                     font=('Microsoft YaHei UI', 15, 'bold')).pack(anchor='center', pady=(2, 0))
            self.cells[k] = v

        # 日志卡
        c5 = tk.Frame(body, bg='white', highlightbackground=LINE, highlightthickness=1)
        c5.pack(fill='both', expand=True)
        in5 = tk.Frame(c5, bg='white')
        in5.pack(fill='both', expand=True, padx=14, pady=12)
        tk.Label(in5, text='日志', bg='white', fg=MUT, anchor='w',
                 font=('Microsoft YaHei UI', 9)).pack(fill='x')
        self.log = tk.Text(in5, height=6, font=('Consolas', 9), wrap='word',
                           relief='flat', bg=CARD, fg='#374151', bd=0,
                           padx=8, pady=6)
        sb = ttk.Scrollbar(in5, command=self.log.yview)
        self.log.configure(yscrollcommand=sb.set)
        self.log.pack(side='left', fill='both', expand=True, pady=(4, 0))
        sb.pack(side='right', fill='y', pady=(4, 0))

        self.update_engine()
        self.root.after(80, self.tick)
        self.root.after(120, self.drain)

    def center(self):
        self.root.update_idletasks()
        w, h = self.root.winfo_width(), self.root.winfo_height()
        sw, sh = self.root.winfo_screenwidth(), self.root.winfo_screenheight()
        x = min(60, max(0, (sw - w) // 2))
        y = min(30, max(0, (sh - h) // 3))
        self.root.geometry('%dx%d+%d+%d' % (w, h, x, y))

    def cur(self):
        for e in self.engines:
            if e[2] == self.v_eng.get():
                return e
        return self.engines[0] if self.engines else None

    def update_engine(self):
        e = self.cur()
        if not e:
            return
        self.lbl_warn.configure(text='耗时较长，2.25 GB 约需数十分钟至数小时' if e[4] else '')

    def pt(self, s):
        self.log.insert('end', s + '\n')
        self.log.see('end')

    def scan_async(self):
        p = self.v_src.get().strip()
        if not p or not os.path.exists(p):
            self.lbl_scan.configure(text='')
            self.stat = None
            return
        threading.Thread(target=self._scan, args=(p,), daemon=True).start()

    def _scan(self, p):
        n = 0; t = 0
        try:
            if os.path.isdir(p):
                for r, _, fs in os.walk(p):
                    for f in fs:
                        try:
                            t += os.path.getsize(os.path.join(r, f)); n += 1
                        except Exception:
                            pass
            else:
                t = os.path.getsize(p); n = 1
        except Exception:
            return
        self.stat = (n, t)
        self.root.after(0, lambda: self.lbl_scan.configure(
            text='已扫描 %s 个文件 · %s' % (format(n, ','), human(t))))
        self.root.after(0, lambda: self.cells['orig'].set(human(t)))

    def pick_src(self):
        p = filedialog.askdirectory(title='选择要压缩的文件夹')
        if p:
            self.v_src.set(p)
            ext = '.zp' if self.cur() and self.cur()[1] == 'zp' else '.cmz'
            self.v_dst.set(p.rstrip('\\/') + ext)

    def pick_file(self):
        p = filedialog.askopenfilename(title='选择文件（压缩源 或 待解压的压缩包）')
        if p:
            self.v_src.set(p)
            low = p.lower()
            if low.endswith('.zp') or low.endswith('.cmz'):
                self.v_dst.set('')
            else:
                ext = '.zp' if self.cur() and self.cur()[1] == 'zp' else '.cmz'
                self.v_dst.set(p + ext)

    def pick_dst(self):
        ext = '.zp' if self.cur() and self.cur()[1] == 'zp' else '.cmz'
        p = filedialog.asksaveasfilename(title='保存为', defaultextension=ext)
        if p:
            self.v_dst.set(p)

    def tick(self):
        if self.busy and self.t0:
            self.v_time.set('%.2f s' % (time.perf_counter() - self.t0))
        self.root.after(80, self.tick)

    def set_busy(self, b):
        self.busy = b
        self.btn_c.configure(state='disabled' if b else 'normal',
                             bg='#9fc7f5' if b else ACCENT)
        self.btn_d.configure(state='disabled' if b else 'normal')
        if b:
            self.btn_x.configure(state='normal', bg='#dc2626', fg='white',
                                 cursor='hand2', text='停止')
        else:
            self.btn_x.configure(state='disabled', bg='#e8eaed', fg='#c0c4c9',
                                 cursor='', text='停止')
        self.v_state.set('压缩中…' if b else '就绪')
        self.pb['value'] = 0
        self.v_pct.set('')

    def reset_cells(self):
        for k in self.cells:
            if k != 'orig':
                self.cells[k].set('—')
        if self.stat:
            self.cells['orig'].set(human(self.stat[1]))
            self.cells['orig'].set(human(self.stat[1]))

    def run(self, cmd):
        self.proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                     text=True, encoding='utf-8', errors='replace',
                                     creationflags=CW, bufsize=1)
        keep = []
        try:
            for raw in self.proc.stdout:
                line = raw.rstrip('\r\n')
                if line.startswith('PROG '):
                    f = line.split()
                    if len(f) >= 3:
                        try:
                            d, t = int(f[1]), int(f[2])
                            if t > 0:
                                v = d * 100.0 / t
                                self.root.after(0, lambda x=v: self.set_prog(x))
                        except Exception:
                            pass
                    continue
                if line.strip():
                    keep.append(line)
        except Exception:
            pass
        self.proc.wait()
        self.proc = None
        return '\n'.join(keep)

    def set_prog(self, pct):
        pct = max(0.0, min(100.0, pct))
        self.pb['value'] = pct
        self.v_pct.set('%.0f%%' % pct)

    def do_cancel(self):
        self.cancelled = True
        if self.proc and self.proc.poll() is None:
            try:
                subprocess.call(['taskkill', '/F', '/T', '/PID', str(self.proc.pid)],
                                creationflags=CW,
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            except Exception:
                pass
            try:
                self.proc.terminate()
            except Exception:
                pass
        self.pt('已停止')

    def _show_cancel(self):
        self.set_busy(False)
        self.v_state.set('已停止')
        self.cells['ratio'].set('已停止')
        self.cells['time'].set('%.2f s' % (time.perf_counter() - self.t0))

    def cmd_for(self, mode, inp, out):
        e = self.cur()
        exe = os.path.join(ENG_DIR, e[0])
        k = e[1]
        if k == 'zp':
            return [exe, mode, inp, out, str(self.v_thr.get())]
        if k == 'dir':
            return [exe, mode, inp, out, str(self.v_thr.get()), '1']
        if k == 'cm':
            return [exe, mode, inp, out, str(self.v_thr.get()), '6', '20']
        return [exe, mode, inp, out, str(self.v_thr.get())]

    def do_compress(self):
        if self.busy:
            return
        src = self.v_src.get().strip()
        dst = self.v_dst.get().strip()
        if not src or not os.path.exists(src):
            messagebox.showerror('zfuse', '请选择要压缩的文件夹或文件')
            return
        if not dst:
            messagebox.showerror('zfuse', '请填写输出文件')
            return
        e = self.cur()
        if not e:
            messagebox.showerror('zfuse', '找不到引擎')
            return
        self.reset_cells()
        self.cancelled = False
        self.set_busy(True)
        self.t0 = time.perf_counter()
        threading.Thread(target=self._cw, args=(src, dst), daemon=True).start()

    def _precomp_trial(self, srcfile, eng_exe):
        """逐文件试算：返回 (method, stage_path, size)
           method='direct' 复制原文件；method='precomp' 用展开后的 pcf"""
        pc = precomp_path()
        if not pc or not os.path.isfile(srcfile):
            return ('direct', srcfile, -1)
        ext = os.path.splitext(srcfile)[1].lower()
        if ext not in PRECOMP_CAND:
            return ('direct', srcfile, -1)
        w = tempfile.mkdtemp(prefix='zfp_')
        try:
            a = os.path.join(w, 'a.arc'); b = os.path.join(w, 'b.arc')
            pcf = os.path.join(w, 'b.pcf')
            self.run([eng_exe, 'c', srcfile, a, '8'])
            szA = os.path.getsize(a) if os.path.exists(a) else -1
            self.run([pc, '-cn', '-t+zg', '-o' + pcf, srcfile])
            szB = -1
            if os.path.exists(pcf) and os.path.getsize(pcf) > 0:
                self.run([eng_exe, 'c', pcf, b, '8'])
                szB = os.path.getsize(b) if os.path.exists(b) else -1
            if szB > 0 and szA > 0 and szB < szA:
                keep = os.path.join(w, 'keep.pcf')
                shutil.move(pcf, keep)
                self.pt('    precomp 更优：%s  %s → %s' % (
                    os.path.basename(srcfile), human(szA), human(szB)))
                return ('precomp', keep, szB)
            return ('direct', srcfile, szA)
        finally:
            for f in ('a.arc', 'b.arc', 'b.pcf'):
                try:
                    p2 = os.path.join(w, f)
                    if os.path.exists(p2): os.remove(p2)
                except Exception: pass

    def _cw_precomp(self, src, dst, e):
        """precomp 流水线：staging → 整体压缩 → manifest"""
        pc = precomp_path()
        if not pc:
            self.pt('未找到 precomp.exe，回退普通模式')
            return False
        eng_exe = os.path.join(ENG_DIR, e[0])
        base = tempfile.mkdtemp(prefix='zfpipe_')
        stage = os.path.join(base, 'stage'); os.makedirs(stage, exist_ok=True)
        manifest = {}
        try:
            files = []
            for root, _, fs in os.walk(src):
                for f in fs:
                    p = os.path.join(root, f)
                    files.append((p, os.path.relpath(p, src)))
            self.pt('precomp 试算中：共 %s 个文件…' % format(len(files), ','))
            for i, (p, rel) in enumerate(files, 1):
                if self.cancelled:
                    self.root.after(0, self._show_cancel); return True
                d = os.path.join(stage, rel)
                dd = os.path.dirname(d)
                if dd: os.makedirs(dd, exist_ok=True)
                method, path, _sz = self._precomp_trial(p, eng_exe)
                if method == 'precomp':
                    shutil.move(path, d)
                    manifest[rel] = 'precomp'
                else:
                    shutil.copy2(p, d)
                    manifest[rel] = 'direct' 
                if i % 200 == 0:
                    self.root.after(0, lambda v=i: self.set_prog(v / len(files) * 60))
            self.pt('打包整体压缩…')
            self.run([eng_exe, 'c', stage, dst, str(self.v_thr.get())])
            if not os.path.exists(dst) or os.path.getsize(dst) == 0:
                self.q_put_err(); return True
            with open(dst + '.manifest.json', 'w', encoding='utf-8') as f:
                json.dump(manifest, f, ensure_ascii=False)
            npre = sum(1 for v in manifest.values() if v == 'precomp')
            self.pt('完成：%d 个文件用 precomp（%d / %d）' % (npre, npre, len(manifest)))
            orig = 0
            for p, _ in files:
                try: orig += os.path.getsize(p)
                except Exception: pass
            self.root.after(0, lambda: self._show_ok(orig, os.path.getsize(dst)))
            return True
        finally:
            shutil.rmtree(base, ignore_errors=True)

    def _cw(self, src, dst):
        e = self.cur()
        tmp = None
        try:
            if os.path.exists(dst):
                os.remove(dst)
            if self.v_pre.get() and os.path.isdir(src):
                try:
                    if self._cw_precomp(src, dst, e):
                        return
                except Exception as ex:
                    self.pt('precomp 流水线异常，回退普通模式：%s' % ex)
            if e[1] == 'zp':
                self.pt('正在压缩 %s …' % e[2])
                log = self.run(self.cmd_for('c', src, dst))
            else:
                tmp = tempfile.mkdtemp(prefix='zf_')
                pak = os.path.join(tmp, 'd.pak')
                packer = os.path.join(HERE, 'zfuse-pack.exe')
                if not os.path.exists(packer):
                    packer = os.path.join(HERE, 'pack.exe')
                self.pt('打包中…')
                self.run([packer, 'c', src, pak])
                if not os.path.exists(pak):
                    self.q_put_err(); return
                self.pt('压缩中（%s）…' % e[2])
                log = self.run(self.cmd_for('c', pak, dst))
            if self.cancelled:
                try:
                    if os.path.exists(dst):
                        os.remove(dst)
                except Exception:
                    pass
                self.root.after(0, self._show_cancel)
                return
            for line in (log or '').strip().splitlines()[-4:]:
                if line.strip():
                    self.pt(line.strip())
            if not os.path.exists(dst) or os.path.getsize(dst) == 0:
                self.q_put_err(); return
            orig = 0
            if os.path.isdir(src):
                for r, _, fs in os.walk(src):
                    for f in fs:
                        try: orig += os.path.getsize(os.path.join(r, f))
                        except Exception: pass
            else:
                orig = os.path.getsize(src)
            self.root.after(0, lambda: self._show_ok(orig, os.path.getsize(dst)))
        except Exception as ex:
            self.pt('异常：%s' % ex)
            self.q_put_err()
        finally:
            if tmp:
                shutil.rmtree(tmp, ignore_errors=True)
            self.root.after(0, lambda: self.set_busy(False))

    def q_put_err(self):
        self.root.after(0, lambda: self.pt('失败'))
        self.root.after(0, lambda: self.cells['ratio'].set('失败'))

    def _show_ok(self, orig, out):
        dt = max(1e-6, time.perf_counter() - self.t0)
        self.cells['orig'].set(human(orig))
        self.cells['out'].set(human(out))
        self.cells['ratio'].set('%.3fx' % (orig / out))
        self.cells['save'].set('%.1f%%' % ((orig - out) / orig * 100))
        self.cells['speed'].set('%.0f MB/s' % (orig / dt / 1048576))
        self.cells['time'].set('%.2f s' % dt)
        self.pt('完成')

    def do_decompress(self):
        if self.busy:
            return
        src = self.v_src.get().strip()
        if not src or not os.path.exists(src):
            messagebox.showerror('zfuse', '请把「源文件夹」改成压缩包路径')
            return
        out = filedialog.askdirectory(title='解压到')
        if not out:
            return
        self.reset_cells()
        self.cancelled = False
        self.set_busy(True)
        self.t0 = time.perf_counter()
        threading.Thread(target=self._dw, args=(src, out), daemon=True).start()

    def _dw_precomp(self, src, out):
        """按 manifest 逆向还原：precomp 的文件用 precomp -r，其余直接搬"""
        pc = precomp_path()
        man_path = src + '.manifest.json'
        try:
            with open(man_path, encoding='utf-8') as f:
                manifest = json.load(f)
        except Exception:
            return None
        base = tempfile.mkdtemp(prefix='zfdw_')
        stage = os.path.join(base, 'stage')
        os.makedirs(stage, exist_ok=True)
        try:
            self.pt('解压归档…')
            self.run(self.cmd_for('d', src, stage))
            os.makedirs(out, exist_ok=True)
            npre = 0
            for rel, method in manifest.items():
                if self.cancelled:
                    self.root.after(0, self._show_cancel); return True
                sp = os.path.join(stage, rel)
                dp = os.path.join(out, rel)
                dd = os.path.dirname(dp)
                if dd: os.makedirs(dd, exist_ok=True)
                if method == 'precomp':
                    self.run([pc, '-r', '-o' + dp, sp])
                    npre += 1
                else:
                    if os.path.exists(sp):
                        shutil.move(sp, dp)
            self.pt('还原完成：%d 个文件经 precomp 重建，共 %d 个' % (npre, len(manifest)))
            return True
        finally:
            shutil.rmtree(base, ignore_errors=True)

    def _dw(self, src, out):
        e = self.cur()
        tmp = None
        try:
            man = src + '.manifest.json'
            if os.path.exists(man) and precomp_path():
                try:
                    if self._dw_precomp(src, out):
                        return
                except Exception as ex:
                    self.pt('precomp 还原异常，回退普通模式：%s' % ex)
            if e[1] == 'zp':
                self.pt('正在解压…')
                log = self.run(self.cmd_for('d', src, out))
            else:
                tmp = tempfile.mkdtemp(prefix='zf_')
                pak = os.path.join(tmp, 'd.pak')
                self.pt('解压中…')
                log = self.run(self.cmd_for('d', src, pak))
                if not os.path.exists(pak):
                    self.q_put_err(); return
                packer = os.path.join(HERE, 'zfuse-pack.exe')
                if not os.path.exists(packer):
                    packer = os.path.join(HERE, 'pack.exe')
                os.makedirs(out, exist_ok=True)
                log = self.run([packer, 'd', pak, out])
            for line in (log or '').strip().splitlines()[-3:]:
                if line.strip():
                    self.pt(line.strip())
            self.pt('已解压到 %s' % out)
        except Exception as ex:
            self.pt('异常：%s' % ex)
        finally:
            if tmp:
                shutil.rmtree(tmp, ignore_errors=True)
            self.root.after(0, lambda: self.set_busy(False))

    def drain(self):
        self.root.after(120, self.drain)


def main():
    root = tk.Tk()
    App(root)
    root.mainloop()

if __name__ == '__main__':
    main()
