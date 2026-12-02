import { useCallback, useEffect, useRef } from "react";
import { create } from "zustand";

import { JsonRpcResponse, useJsonRpc } from "@hooks/useJsonRpc";
import { useCapability, useRTCStore, useVideoStore } from "@hooks/stores";
import {
  FULL_PICTURE,
  litPart,
  nextScreen,
  NO_SCREEN,
  type PictureArea,
  screenArea,
  type ScreenState,
} from "@/utils/pictureBars";

// What the target gets from absolute positions: the absolute mouse, a pen
// (Android), or the absolute mouse for the position with the buttons of the
// relative one (iPad). The device stores it.
export type PointerType = "mouse" | "pen" | "hybrid";

interface PointerState {
  pointerType: PointerType;
  area: PictureArea;
  // The channel of a change that has no reply yet. A reply can only come on
  // it, so after a reconnect the change no longer waits.
  changingOn: RTCDataChannel | null;
  setPointerType: (pointerType: PointerType) => void;
  setArea: (area: PictureArea) => void;
  setChangingOn: (channel: RTCDataChannel | null) => void;
}

export const usePointerStore = create<PointerState>(set => ({
  pointerType: "mouse",
  area: FULL_PICTURE,
  changingOn: null,
  setPointerType: pointerType => set({ pointerType }),
  setArea: area => set({ area }),
  setChangingOn: changingOn => set({ changingOn }),
}));

const SAMPLE_WIDTH = 640;
const SAMPLE_INTERVAL_MS = 500;

export function usePointerType() {
  const { send } = useJsonRpc();
  const hasPointerTypes = useCapability("pointer_types");
  const rpcDataChannel = useRTCStore(state => state.rpcDataChannel);
  const { pointerType, changingOn, setPointerType, setChangingOn } = usePointerStore();
  const changing = changingOn !== null && changingOn === rpcDataChannel;

  // Calls done once the read has a reply, or when it could not be sent.
  const readPointerType = useCallback(
    async (done?: () => void) => {
      const sent = await send("getPointerType", {}, (resp: JsonRpcResponse) => {
        if (!("error" in resp)) setPointerType(resp.result as PointerType);
        done?.();
      });
      if (!sent) done?.();
    },
    [send, setPointerType],
  );

  useEffect(() => {
    if (hasPointerTypes) void readPointerType();
    else setPointerType("mouse");
  }, [hasPointerTypes, rpcDataChannel, readPointerType, setPointerType]);

  // One change at a time, so that the last choice is the one that stays.
  const changePointerType = useCallback(
    async (type: PointerType, onError: (error: string) => void) => {
      if (!rpcDataChannel) return onError("not connected");
      if (usePointerStore.getState().changingOn === rpcDataChannel) return;
      const channel = rpcDataChannel;
      // After a reconnect, a change on the new channel is not this one.
      const done = () => {
        if (usePointerStore.getState().changingOn === channel) setChangingOn(null);
      };
      setChangingOn(channel);
      const sent = await send("setPointerType", { type }, (resp: JsonRpcResponse) => {
        if ("error" in resp) {
          // The device can have stored the type and then failed to apply it,
          // so the next change waits until the type is read again.
          void readPointerType(done);
          return onError(String(resp.error.data ?? resp.error.message));
        }
        setPointerType(resp.result as PointerType);
        done();
      });
      if (!sent) {
        done();
        onError("not connected");
      }
    },
    [readPointerType, rpcDataChannel, send, setChangingOn, setPointerType],
  );

  return { hasPointerTypes, pointerType, changing, changePointerType };
}

// Finds the bars of the picture while the hybrid needs them: an iPad takes a
// position on its own screen. An Android device takes the position in the
// whole picture, bars included.
export function usePictureArea(video: React.RefObject<HTMLVideoElement | null>) {
  const pointerType = usePointerStore(state => state.pointerType);
  const setArea = usePointerStore(state => state.setArea);
  const hdmiState = useVideoStore(state => state.hdmiState);
  const screen = useRef<ScreenState>(NO_SCREEN);

  // The cable or the device can have changed, and the last frame stays.
  useEffect(() => {
    screen.current = { ...screen.current, fresh: true, last: null };
  }, [hdmiState]);

  useEffect(() => {
    screen.current = NO_SCREEN;
    setArea(FULL_PICTURE);
    if (pointerType !== "hybrid") return;
    const canvas = document.createElement("canvas");
    const context = canvas.getContext("2d", { willReadFrequently: true });
    let size = "";
    const timer = setInterval(() => {
      const element = video.current;
      if (!context || !element?.videoWidth || element.readyState < 2 || document.hidden) return;
      const aspect = element.videoWidth / element.videoHeight;
      const newSize = `${element.videoWidth}x${element.videoHeight}`;
      if (newSize !== size) {
        size = newSize;
        screen.current = NO_SCREEN;
        canvas.width = SAMPLE_WIDTH;
        canvas.height = Math.round(SAMPLE_WIDTH / aspect);
      }
      context.drawImage(element, 0, 0, canvas.width, canvas.height);
      const { data } = context.getImageData(0, 0, canvas.width, canvas.height);
      const lit = litPart(data, canvas.width, canvas.height);
      screen.current = nextScreen(screen.current, lit, aspect);
      setArea(screenArea(screen.current.shape, aspect));
    }, SAMPLE_INTERVAL_MS);
    return () => clearInterval(timer);
  }, [pointerType, setArea, video]);
}
