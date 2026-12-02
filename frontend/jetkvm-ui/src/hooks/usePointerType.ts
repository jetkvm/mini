import { useCallback, useEffect } from "react";
import { create } from "zustand";

import { JsonRpcResponse, useJsonRpc } from "@hooks/useJsonRpc";
import { useCapability, useRTCStore } from "@hooks/stores";

// What the target gets from absolute positions: the absolute mouse, or a pen
// (Android). The device stores it.
export type PointerType = "mouse" | "pen";

interface PointerState {
  pointerType: PointerType;
  setPointerType: (pointerType: PointerType) => void;
}

export const usePointerStore = create<PointerState>(set => ({
  pointerType: "mouse",
  setPointerType: pointerType => set({ pointerType }),
}));

export function usePointerType() {
  const { send } = useJsonRpc();
  const hasPointerTypes = useCapability("pointer_types");
  const rpcDataChannel = useRTCStore(state => state.rpcDataChannel);
  const { pointerType, setPointerType } = usePointerStore();

  const readPointerType = useCallback(() => {
    send("getPointerType", {}, (resp: JsonRpcResponse) => {
      if (!("error" in resp)) setPointerType(resp.result as PointerType);
    });
  }, [send, setPointerType]);

  useEffect(() => {
    if (hasPointerTypes) readPointerType();
    else setPointerType("mouse");
  }, [hasPointerTypes, rpcDataChannel, readPointerType, setPointerType]);

  const changePointerType = useCallback(
    (type: PointerType, onError: (error: string) => void) => {
      send("setPointerType", { type }, (resp: JsonRpcResponse) => {
        if ("error" in resp) {
          // The device can have stored the type and then failed to apply it.
          readPointerType();
          return onError(String(resp.error.data ?? resp.error.message));
        }
        setPointerType(resp.result as PointerType);
      });
    },
    [readPointerType, send, setPointerType],
  );

  return { hasPointerTypes, pointerType, changePointerType };
}
