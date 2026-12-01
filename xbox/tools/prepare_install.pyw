"""Windows GUI for preparing a playable original Xbox folder."""
import hashlib
from pathlib import Path
import queue
import shutil
import tempfile
import threading
import tkinter as tk
from tkinter import filedialog, messagebox, ttk

from build_hd_pack import build_pack


ROM_HASHES = {
    "e7085e013123537f34e0edec8801318016da4dbac424172d6dc5f3b67d98642c",
    "2802bf4135842f7c8d254349ed7ac2641f6d7ff45e9d2d01304e1455706dd103",
}


def prepare(xbe, rom, textures, parent, progress):
    output = parent / "SotE"
    if output.exists():
        raise ValueError(f"Choose a destination without an existing SotE folder.\n{output}")
    if xbe.name.lower() != "default.xbe" or not xbe.is_file():
        raise ValueError("Choose default.xbe from the Xbox build.")
    if not rom.is_file() or not parent.is_dir():
        raise ValueError("Choose your ROM and an existing destination folder.")
    if textures and not (textures / "SotE_AI_Upscale").is_dir():
        raise ValueError("Choose the desktop textures folder containing SotE_AI_Upscale and SotE_V1_HD.")
    with tempfile.TemporaryDirectory(prefix=".sote-prep-", dir=parent) as temp:
        stage = Path(temp) / "SotE"
        stage.mkdir()
        progress("Verifying your ROM…")
        installed = stage / "sote.us.v1.2.z64"
        shutil.copyfile(rom, installed)
        with installed.open("rb") as stream:
            if hashlib.file_digest(stream, "sha256").hexdigest() not in ROM_HASHES:
                raise ValueError("Use a supported USA revision 1.2 big-endian ROM (.z64).")
        shutil.copyfile(xbe, stage / "default.xbe")
        pack = stage / "hdtextures"
        existing = xbe.parent / "hdtextures"
        if textures:
            build_pack(textures, pack, progress=progress)
        elif existing.exists():
            progress("Copying the Xbox texture bundle…")
            pack.mkdir()
            for name in ("textures.xhb", "index.bin", "hash_index.bin"):
                shutil.copyfile(existing / name, pack / name)
        stage.rename(output)
    return output


def main():
    root = tk.Tk()
    root.title("Shadows of the Empire · Xbox Install Prep")
    frame = ttk.Frame(root, padding=18)
    frame.pack(fill="both", expand=True)
    root.columnconfigure(0, weight=1)
    frame.columnconfigure(0, weight=1)
    fields = []
    controls = []

    def field(label, browse):
        value = tk.StringVar()
        row = len(fields) * 2
        ttk.Label(frame, text=label).grid(row=row, column=0, sticky="w")
        entry = ttk.Entry(frame, textvariable=value, width=65)
        entry.grid(row=row + 1, column=0, sticky="ew", pady=(2, 10))
        def choose():
            path = browse()
            if path:
                value.set(path)
        button = ttk.Button(frame, text="Browse…", command=choose)
        button.grid(row=row + 1, column=1, padx=(8, 0), pady=(2, 10))
        controls.extend((entry, button))
        fields.append(value)

    field("Xbox executable", lambda: filedialog.askopenfilename(filetypes=[("Xbox build", "default.xbe")]))
    field("USA revision 1.2 ROM", lambda: filedialog.askopenfilename(filetypes=[("Big-endian ROM", "*.z64")]))
    field("Desktop textures folder (optional)", filedialog.askdirectory)
    field("Destination for the new SotE folder", filedialog.askdirectory)
    status = tk.StringVar(value="Leave textures blank to use the pack included with your Xbox build, if present.")
    ttk.Label(frame, textvariable=status, wraplength=480).grid(row=8, columnspan=2, sticky="w")
    events = queue.Queue()

    def start():
        xbe, rom, textures, parent = (v.get().strip() for v in fields)
        if not all((xbe, rom, parent)):
            messagebox.showerror("Missing selection", "Choose the Xbox executable, ROM and destination.")
            return
        for widget in controls:
            widget.state(["disabled"])
        root.protocol("WM_DELETE_WINDOW", lambda: messagebox.showinfo("Preparing folder", "Please wait for preparation to finish."))
        def worker():
            try:
                result = prepare(Path(xbe), Path(rom), Path(textures) if textures else None,
                                 Path(parent), lambda msg: events.put(("progress", msg)))
                events.put(("done", str(result)))
            except Exception as exc:
                events.put(("error", str(exc)))
        threading.Thread(target=worker).start()
        root.after(100, poll)

    def poll():
        while not events.empty():
            kind, msg = events.get_nowait()
            if kind == "progress":
                status.set(msg)
                continue
            for widget in controls:
                widget.state(["!disabled"])
            root.protocol("WM_DELETE_WINDOW", root.destroy)
            if kind == "done":
                status.set(f"Ready to transfer: {msg}")
                messagebox.showinfo("Xbox folder ready", f"Transfer this folder to your Xbox games directory:\n{msg}")
            else:
                status.set("Preparation failed.")
                messagebox.showerror("Preparation failed", msg)
            return
        root.after(100, poll)

    button = ttk.Button(frame, text="Prepare Xbox folder", command=start)
    button.grid(row=9, columnspan=2, sticky="e", pady=(12, 0))
    controls.append(button)
    root.mainloop()


if __name__ == "__main__":
    main()
