"""Decode the emitted firmware bytes and check the advertised mode contract."""
import re
import unittest
from tools.edid.generate_presets import OUTPUT, render

MONITOR_NAMES = {'default': 'JetKVM v1', 'dell_d2721h': 'DELL D2721H',
                 'jetkvm_720p60': 'JetKVM 720p'}

class PresetTests(unittest.TestCase):
    def test_firmware_modes(self):
        text = OUTPUT.read_text()
        self.assertEqual(text, render())
        arrays = re.findall(r's_edid_(\w+)\[256\] = \{(.*?)\};', text, re.S)
        self.assertEqual([name for name, _ in arrays], list(MONITOR_NAMES))
        product_codes = set()
        for name, body in arrays:
            data = bytes(int(x, 16) for x in re.findall(r'0x([0-9a-f]{2})', body))
            self.assertEqual(len(data), 256)
            # Manufacturer ID: three 5-bit letters, big-endian. "CID" is the
            # ID reserved for a company without a PNP ID of its own.
            self.assertEqual(data[8:10].hex(), '10ac' if name == 'dell_d2721h' else '0d24')
            pnp = int.from_bytes(data[8:10], 'big')
            self.assertFalse(pnp & 0x8000)
            letters = ''.join(chr(64 + (pnp >> shift & 31)) for shift in (10, 5, 0))
            self.assertEqual(letters, 'DEL' if name == 'dell_d2721h' else 'CID')
            product_codes.add(data[8:12])
            # Monitor name: the 0xfc display descriptor, ended by 0x0a.
            names = [data[i+5:i+18].split(b'\n')[0].decode()
                     for i in range(54, 126, 18) if data[i:i+5] == bytes([0, 0, 0, 0xfc, 0])]
            self.assertEqual(names, [MONITOR_NAMES[name]])
            if name != 'dell_d2721h':
                # OS Services on the host finds the KVM's display by this prefix.
                self.assertTrue(names[0].startswith('JetKVM'))
            self.assertEqual(data[126], 1)
            self.assertEqual(sum(data[:128]) % 256, 0)
            self.assertEqual(sum(data[128:]) % 256, 0)
            # Established timings: 640x480p60 and 800x600p60 alone.
            self.assertEqual(data[35:38], bytes([0x21, 0, 0]))
            self.assertEqual(data[38:54], b'\x01\x01' * 8)
            self.assertFalse(data[24] & 1)  # no inferred GTF modes
            ext = data[128:]
            self.assertEqual(ext[:2], b'\x02\x03')
            self.assertFalse(ext[3] & 0x40, f'{name} advertises Basic Audio')
            vics = []
            products = []
            pos = 4
            while pos < ext[2]:
                tag, size = ext[pos] >> 5, ext[pos] & 31
                self.assertNotIn(tag, (1, 4), f'{name} advertises audio or speakers')
                self.assertLessEqual(pos + 1 + size, ext[2])
                block = ext[pos+1:pos+1+size]
                if tag == 2:
                    vics.extend(x & 127 for x in block)
                if tag == 7 and block[:1] == b'\x21':
                    products.append(block[1:])
                pos += size + 1
            self.assertEqual(pos, ext[2])
            # 1080p30, 720p30, 720p60 and 640x480p60, the preferred one first.
            self.assertEqual(vics, [4, 34, 62, 1] if name == 'jetkvm_720p60' else [34, 62, 4, 1])
            # Product Information Data Block: OUI 30-52-53 (most significant
            # byte first) and version 0, without a product name.
            self.assertEqual(products, [] if name == 'dell_d2721h'
                             else [bytes([0x30, 0x52, 0x53, 0])])
            # IT formats underscanned, one native detailed timing, and a Video
            # Capability Data Block with selectable quantization ranges.
            self.assertTrue(ext[3] & 0x80)
            self.assertEqual(ext[3] & 0x0f, 1)
            self.assertIn(bytes([0xe2, 0x00, 0xcf]), bytes(ext[4:ext[2]]))
            modes = []
            for d in [data[54:72]] + [ext[i:i+18] for i in range(ext[2], 110, 18)]:
                clock = int.from_bytes(d[:2], 'little') * 10000
                if not clock:
                    continue
                w, hb = d[2] + ((d[4] & 240) << 4), d[3] + ((d[4] & 15) << 8)
                h, vb = d[5] + ((d[7] & 240) << 4), d[6] + ((d[7] & 15) << 8)
                fps = clock / ((w + hb) * (h + vb))
                self.assertGreater(fps, 29.5)
                self.assertLessEqual(fps, 60 if (w, h) == (1280, 720) else 30)
                self.assertFalse(d[17] & 128)  # no interlaced modes
                modes.append((w, h))
            self.assertEqual(modes[0], (1280,720) if name == 'jetkvm_720p60' else (1920,1080))
            self.assertEqual(set(modes[1:]), {(1024,768), (1280,800), (1280,1024),
                                              (1440,900), (1680,1050)})
        # A computer keeps a display's settings under its vendor and product
        # code; each preset must be a display of its own.
        self.assertEqual(len(product_codes), len(arrays))


if __name__ == '__main__':
    unittest.main()
