#!/usr/bin/python3

import sys
from PIL import Image

def convert_to_rgb565(image_path, output_path, width, height):
    # Open and resize to perfectly fit your display
    img = Image.open(image_path).resize((width, height)).convert('RGB')
    
    with open(output_path, 'w') as f:
        f.write("#include <Arduino.h>\n\n")
        f.write(f"// Image Dimensions: {width}x{height}\n")
        f.write(f"const list PROGMEM unsigned short background_bitmap[{width * height}] = {{\n")
        
        pixels = list(img.getdata())
        hex_lines = []
        
        for i, (r, g, b) in enumerate(pixels):
            # Convert 8-bit R,G,B to 16-bit RGB565
            r565 = (r >> 3) << 11
            g565 = (g >> 2) << 5
            b565 = b >> 3
            rgb565 = r565 | g565 | b565
            
            hex_lines.append(f"0x{rgb565:04X}")
            
            # Format with 12 hex values per line for code readability
            if len(hex_lines) == 12:
                f.write("    " + ", ".join(hex_lines) + ",\n")
                hex_lines = []
                
        if hex_lines:
            f.write("    " + ", ".join(hex_lines) + "\n")
            
        f.write("};\n")
    print(f"Success! Saved as {output_path}")

# Example: target 240x320 screen resolution
convert_to_rgb565('gauges2.bmp', 'bg_gauges.h', 320, 480)

