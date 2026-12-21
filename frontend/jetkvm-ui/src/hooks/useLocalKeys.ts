import { type FocusEvent, type KeyboardEvent, useRef } from "react";

// A key held before focus moved here still needs its release on the host.
export function useLocalKeys() {
  const pressed = useRef(new Set<string>());
  return {
    onKeyDown(event: KeyboardEvent) {
      if (!event.repeat) pressed.current.add(event.code);
      event.stopPropagation();
    },
    onKeyUp(event: KeyboardEvent) {
      if (pressed.current.delete(event.code)) event.stopPropagation();
    },
    onBlur(event: FocusEvent) {
      if (event.currentTarget.contains(event.relatedTarget)) return;
      pressed.current.clear();
    },
  };
}
