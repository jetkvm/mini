import {
  createContext,
  type ReactNode,
  type RefObject,
  useCallback,
  useContext,
  useEffect,
  useLayoutEffect,
  useRef,
} from "react";
import { createPortal } from "react-dom";

const GAP = 8;

const CloseContext = createContext<() => void>(() => undefined);

export function usePopoverClose() {
  return useContext(CloseContext);
}

export function Popover({
  label,
  triggerRef,
  onClose,
  children,
}: {
  label: string;
  triggerRef: RefObject<HTMLButtonElement | null>;
  onClose: () => void;
  children: ReactNode;
}) {
  const panelRef = useRef<HTMLDivElement>(null);
  const closeRef = useRef<() => void>(onClose);
  closeRef.current = onClose;
  const close = useCallback(() => {
    if (panelRef.current) closeRef.current();
  }, []);

  const place = useCallback(() => {
    const anchor = triggerRef.current?.getBoundingClientRect();
    const panel = panelRef.current;
    if (!anchor || !panel) return;
    const room = window.innerWidth - panel.offsetWidth - GAP;
    panel.style.left = `${Math.max(GAP, Math.min(anchor.left, room))}px`;
    panel.style.top = `${anchor.bottom + GAP}px`;
    panel.style.maxHeight = `${window.innerHeight - anchor.bottom - GAP * 2}px`;
  }, [triggerRef]);

  // A resize can move the trigger into or out of More during an upload.
  useLayoutEffect(place);
  useLayoutEffect(() => {
    if (!window.matchMedia("(prefers-reduced-motion: reduce)").matches) {
      panelRef.current?.querySelectorAll("[data-stagger] > *").forEach((part, index) =>
        part.animate([{ opacity: 0, transform: "translateY(6px)" }, {}], {
          duration: 400,
          delay: Math.min(index, 4) * 30,
          easing: "cubic-bezier(0.16, 1, 0.3, 1)",
          fill: "backwards",
        }),
      );
    }
    window.addEventListener("resize", place);
    window.addEventListener("scroll", place, true);
    return () => {
      window.removeEventListener("resize", place);
      window.removeEventListener("scroll", place, true);
    };
  }, [place]);

  useEffect(() => {
    const panel = panelRef.current;
    panel?.focus({ preventScroll: true });

    const layers = '[role="menu"], [role="listbox"], [role="dialog"]';
    const onPointerDown = (event: PointerEvent) => {
      const target = event.target as Element;
      if (panel?.contains(target) || triggerRef.current?.contains(target)) return;
      if (target.closest("#headlessui-portal-root")) return;
      close();
    };
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key !== "Escape") return;
      if (document.querySelector(`#headlessui-portal-root :is(${layers})`)) return;
      if (panel?.querySelector('[role="listbox"]')) return;
      triggerRef.current?.focus();
      close();
    };
    document.addEventListener("pointerdown", onPointerDown, true);
    document.addEventListener("keydown", onKeyDown, true);
    return () => {
      document.removeEventListener("pointerdown", onPointerDown, true);
      document.removeEventListener("keydown", onKeyDown, true);
    };
  }, [close, triggerRef]);

  return createPortal(
    <div
      ref={panelRef}
      role="dialog"
      aria-label={label}
      tabIndex={-1}
      className="fixed top-0 left-0 z-10 flex w-[420px] max-w-[calc(100vw-16px)] origin-top-left animate-drop flex-col outline-none *:min-h-0 *:overflow-y-auto motion-reduce:animate-none"
    >
      <CloseContext.Provider value={close}>{children}</CloseContext.Provider>
    </div>,
    document.body,
  );
}
