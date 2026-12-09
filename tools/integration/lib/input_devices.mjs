// Linux makes one input device for each HID function of the Mini.
const INPUT_TYPES = {
  keyboard: ['keyboard'],
  absolute_mouse: ['absolute_mouse'],
  relative_mouse: ['relative_mouse'],
};

/** The types of the Mini's input devices in a remote agent's /input/devices list, sorted. */
export const jetkvmInputTypes = devices => devices.filter(device => device.is_jetkvm).map(device => device.type).sort();

/** The types of the input devices that a Linux host lists for the Mini's HID functions, sorted. */
export const expectedInputTypes = functions => functions.flatMap(name => INPUT_TYPES[name]).sort();

/** The Mini's HID functions that are on in a getUsbDevices result. */
export const hidFunctions = devices => Object.keys(INPUT_TYPES).filter(name => devices[name]);
