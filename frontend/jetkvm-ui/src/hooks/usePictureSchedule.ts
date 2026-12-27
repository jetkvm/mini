import { useEffect, useRef, useSyncExternalStore } from "react";

import { isMac, isWindows } from "@/utils";
import { keepPictureSchedule } from "@/webrtc/pictureSchedule";
import { useRTCStore, useVideoStore } from "@hooks/stores";
import { useJsonRpc } from "@hooks/useJsonRpc";

const subscribeVisibility = (changed: () => void) => {
  document.addEventListener("visibilitychange", changed);
  return () => document.removeEventListener("visibilitychange", changed);
};
const pageVisible = () => document.visibilityState === "visible";

const replyTimeoutMs = 1000;

const platform = isMac() ? "mac" : isWindows() ? "windows" : "other";

/** Steers when OS Services captures, so that the pictures fit this screen. */
export default function usePictureSchedule() {
  const { send } = useJsonRpc();
  const peerConnection = useRTCStore(state => state.peerConnection);
  const offered = useVideoStore(state => state.osServices.videoSchedule === true);
  const visible = useSyncExternalStore(subscribeVisibility, pageVisible);
  const calls = useRef<{ send: typeof send; last: Promise<void> }>(null);

  useEffect(
    function schedulePictures() {
      const receiver = peerConnection?.getReceivers().find(r => r.track.kind === "video");
      if (!receiver || !offered || !visible) return;
      const abort = new AbortController();
      if (calls.current?.send !== send) calls.current = { send, last: Promise.resolve() };
      const queue = calls.current;
      const steer = (periodUs: number, shiftUs: number) => {
        queue.last = queue.last.then(
          () =>
            new Promise(resolve => {
              void send("setVideoSchedule", { periodUs, shiftUs }, () => resolve(), {
                ms: replyTimeoutMs,
                onTimeout: resolve,
              }).then(sent => {
                if (!sent) resolve();
              });
            }),
        );
      };
      void keepPictureSchedule(receiver, steer, abort.signal, platform);
      return () => {
        abort.abort();
        steer(0, 0);
      };
    },
    [peerConnection, offered, visible, send],
  );
}
