interface Size {
  width: number;
  height: number;
}

export function isWholeMultiple(video: Size, box: Size, devicePixelRatio: number) {
  const scale = devicePixelRatio * Math.min(box.width / video.width, box.height / video.height);
  const multiple = Math.round(scale);
  // The browser rounds clientWidth and clientHeight, which can put the scale slightly off.
  return multiple > 1 && Math.abs(scale - multiple) * video.width < 1;
}
