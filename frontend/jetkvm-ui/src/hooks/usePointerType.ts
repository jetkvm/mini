import { useCallback, useEffect } from "react";
import { create } from "zustand";

import { JsonRpcResponse, useJsonRpc } from "@hooks/useJsonRpc";
import { useCapability, useRTCStore } from "@hooks/stores";

// What the target gets from absolute positions: the absolute mouse, or a pen
// (Android). The device stores it.
export type PointerType = "mouse" | "pen";

interface PointerState {
  pointerType: PointerType;
  // The channel of a change that has no reply yet. A reply can only come on
  // it, so after a reconnect the change no longer waits.
  changingOn: RTCDataChannel | null;
  setPointerType: (pointerType: PointerType) => void;
  setChangingOn: (channel: RTCDataChannel | null) => void;
}

export const usePointerStore = create<PointerState>(set => ({
  pointerType: "mouse",
  changingOn: null,
  setPointerType: pointerType => set({ pointerType }),
  setChangingOn: changingOn => set({ changingOn }),
}));

export function usePointerType() {
  const { send } = useJsonRpc();
  const hasPointerTypes = useCapability("pointer_types");
  const rpcDataChannel = useRTCStore(state => state.rpcDataChannel);
  const { pointerType, changingOn, setPointerType, setChangingOn } = usePointerStore();
  const changing = changingOn !== null && changingOn === rpcDataChannel;

  const readPointerType = useCallback(() => {
    send("getPointerType", {}, (resp: JsonRpcResponse) => {
      if (!("error" in resp)) setPointerType(resp.result as PointerType);
    });
  }, [send, setPointerType]);

  useEffect(() => {
    if (hasPointerTypes) readPointerType();
    else setPointerType("mouse");
  }, [hasPointerTypes, rpcDataChannel, readPointerType, setPointerType]);

  // One change at a time, so that the last choice is the one that stays.
  const changePointerType = useCallback(
    async (type: PointerType, onError: (error: string) => void) => {
      if (!rpcDataChannel) return onError("not connected");
      if (usePointerStore.getState().changingOn === rpcDataChannel) return;
      setChangingOn(rpcDataChannel);
      const sent = await send("setPointerType", { type }, (resp: JsonRpcResponse) => {
        setChangingOn(null);
        if ("error" in resp) {
          // The device can have stored the type and then failed to apply it.
          readPointerType();
          return onError(String(resp.error.data ?? resp.error.message));
        }
        setPointerType(resp.result as PointerType);
      });
      if (!sent) {
        setChangingOn(null);
        onError("not connected");
      }
    },
    [readPointerType, rpcDataChannel, send, setChangingOn, setPointerType],
  );

  return { hasPointerTypes, pointerType, changing, changePointerType };
}
