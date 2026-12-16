import { type ReactNode, useLayoutEffect, useRef } from "react";
import { Drawer } from "vaul";

import { useLocalKeys } from "@hooks/useLocalKeys";

export function Sheet({
  triggerId,
  onFocusChange,
  open,
  onClose,
  label,
  children,
}: {
  triggerId: string;
  onFocusChange: (focused: boolean) => void;
  open: boolean;
  onClose: () => void;
  label: string;
  children: ReactNode;
}) {
  const localKeys = useLocalKeys();
  const focus = useRef<AbortController | null>(null);
  useLayoutEffect(() => {
    return () => {
      focus.current?.abort();
      focus.current = null;
      onFocusChange(false);
    };
  }, [onFocusChange]);

  return (
    <Drawer.Root open={open} onOpenChange={next => !next && onClose()} autoFocus>
      <Drawer.Portal>
        <Drawer.Overlay className="fixed inset-0 z-20 bg-slate-950/35 dark:bg-black/60" />
        <Drawer.Content
          aria-describedby={undefined}
          onOpenAutoFocus={() => {
            focus.current?.abort();
            focus.current = new AbortController();
            onFocusChange(true);
          }}
          onCloseAutoFocus={event => {
            event.preventDefault();
            if (!focus.current) return;
            const trigger = document.getElementById(triggerId);
            trigger?.focus({ preventScroll: true });
            if (!trigger || document.activeElement !== trigger) {
              onFocusChange(false);
              return;
            }
            // The video trap must stay paused until the user leaves the toolbar button.
            trigger.addEventListener("blur", () => onFocusChange(false), {
              once: true,
              signal: focus.current.signal,
            });
          }}
          {...localKeys}
          onPaste={event => event.stopPropagation()}
          className="fixed inset-x-0 bottom-0 z-20 flex h-[86dvh] flex-col overflow-hidden rounded-t-2xl bg-column pb-[env(safe-area-inset-bottom)] shadow-panel outline-none"
        >
          <Drawer.Title className="sr-only">{label}</Drawer.Title>
          <div aria-hidden className="mx-auto mt-2 h-1 w-9 shrink-0 rounded-full bg-line-strong" />
          {children}
        </Drawer.Content>
      </Drawer.Portal>
    </Drawer.Root>
  );
}
