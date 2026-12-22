// Bridge between the React UI and the native WinTrack host (WebView2).
//
// Protocol (all messages are JSON strings):
//   UI   -> host : { id: number, cmd: string, args: object }
//   host -> UI   : { id: number, ok: true, result: any } | { id: number, ok: false, error: string }
// Backend commands keep their original names and camelCase argument keys, so
// call sites such as `invoke("get_daily_usage", { date })` are unchanged.
// Native shell services use the `native_*` command names below.

interface WebView2Bridge {
  postMessage(message: string): void;
  addEventListener(type: "message", listener: (event: MessageEvent) => void): void;
}

declare global {
  interface Window {
    chrome?: { webview?: WebView2Bridge };
    /** Injected by the host before the page loads. */
    __WINTRACK__?: { windowLabel: string };
  }
}

type Pending = { resolve: (value: unknown) => void; reject: (reason: string) => void };

const webview = typeof window !== "undefined" ? window.chrome?.webview : undefined;
const pending = new Map<number, Pending>();
let nextId = 1;

if (webview) {
  webview.addEventListener("message", (event: MessageEvent) => {
    let msg: { id?: number; ok?: boolean; result?: unknown; error?: string };
    try {
      msg = typeof event.data === "string" ? JSON.parse(event.data) : event.data;
    } catch {
      return;
    }
    if (typeof msg.id !== "number") return;
    const entry = pending.get(msg.id);
    if (!entry) return;
    pending.delete(msg.id);
    if (msg.ok) entry.resolve(msg.result ?? null);
    else entry.reject(msg.error ?? "Unknown error");
  });
}

/** True when running inside the native WinTrack host (false in a plain browser / `vite dev`). */
export const isNative = (): boolean => !!webview;

/** Calls a backend command. Rejects with the error message string on failure. */
export function invoke<T>(cmd: string, args: Record<string, unknown> = {}): Promise<T> {
  if (!webview) return Promise.reject("Native bridge is not available");
  const id = nextId++;
  return new Promise<T>((resolve, reject) => {
    pending.set(id, { resolve: resolve as (value: unknown) => void, reject });
    webview.postMessage(JSON.stringify({ id, cmd, args }));
  });
}

/** Label of the window this page runs in: "main" or "soft-lock". */
export const windowLabel = (): string => window.__WINTRACK__?.windowLabel ?? "main";

export const closeCurrentWindow = (): Promise<void> => invoke<void>("native_close_window");

export const nativeSetAutostart = (enabled: boolean): Promise<void> =>
  invoke<void>("native_set_autostart", { enabled });

export const nativeNotify = (title: string, body: string): Promise<void> =>
  invoke<void>("native_notify", { title, body });

/** Native "Save as" dialog. Resolves to the chosen path, or null if cancelled. */
export const nativePickSavePath = (format: "csv" | "json"): Promise<string | null> =>
  invoke<string | null>("native_pick_save_path", { format });

/** Native folder picker. Resolves to the chosen path, or null if cancelled. */
export const nativePickFolder = (title: string): Promise<string | null> =>
  invoke<string | null>("native_pick_folder", { title });
