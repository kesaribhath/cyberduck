# Black ES3C28P 4-Button Pocket E-Reader (Cloud Compile)

Compact **102.5 × 97 × 15.8 mm** 4-Button E-reader OS with **.EPUB**, **.TXT**, **4-Button Strip (`IO2`)**, and **Bluetooth Keyboard**.

## Steps
1. Upload the entire contents of this ZIP to a new GitHub repository (make sure `.github/workflows/build-es3c28p.yml` is included).
2. Open the **Actions** tab in your GitHub repo -> click **Build ES3C28P Firmware** -> click **Run workflow**.
3. Wait ~2 minutes, then scroll to **Artifacts** and download **ES3C28P-Merged-Firmware**.
4. Plug your Black ES3C28P into USB-C, open **esp.huhn.me** in Chrome/Edge, and flash either merged `.bin` at address **0x0**:
   - `Test_Keyboard_28Screen_MERGED.bin` — test your Bluetooth keyboard right now on the built-in 2.8" screen.
   - `Pocket_SimpleUI_KOReader_MERGED.bin` — final 4-Button + BLE SimpleUI + KOReader (.EPUB/.TXT) OS.