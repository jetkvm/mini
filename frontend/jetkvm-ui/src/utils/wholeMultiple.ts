interface Size {
  width: number;
  height: number;
}

export function isWholeMultiple(video: Size, box: Size, devicePixelRatio: number) {
  const heightLimits = box.height / video.height < box.width / video.width;
  const source = heightLimits ? video.height : video.width;
  const shown = (heightLimits ? box.height : box.width) * devicePixelRatio;
  const multiple = Math.round(shown / source);
  // The browser rounds clientWidth and clientHeight, each by up to half a CSS pixel.
  return multiple > 1 && Math.abs(shown - multiple * source) <= devicePixelRatio / 2;
}
