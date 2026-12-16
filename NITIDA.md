# Nitida — fork di Open Camera con fusione di raffiche RAW

Obiettivo: foto il più vicine possibile a un iPhone dal **Nothing Phone 2a** (e da qualsiasi
telefono Camera2 con RAW), rifacendo la catena di fotografia computazionale: raffica RAW,
allineamento, fusione, sviluppo.

Base: Open Camera (GPLv3, `https://git.code.sf.net/p/opencamera/code`), clonato il 15 dic 2026.
Il fork resta GPLv3. Id app `io.github.mrcchz.nitida`, nome «Nitida».

Icona e nome (16 dic 2026): `app_name` è «Nitida» in **tutte** le lingue (le traduzioni di Open Camera lo
sovrascrivevano: sul telefono in italiano si leggeva «Open Camera»). Icona: anelli dot-matrix bianchi su nero con
punto rosso, generata da `tools/icon/make_icon.py` (vettoriale adattiva + monocromatica, PNG legacy, 512 px in
`tools/icon/out/`). Per cambiarla si modifica lo script e lo si rilancia dalla root.

Stile interno (16 dic 2026), coerente con l'icona: nero/bianco/grigio e **un solo accento, rosso `#D71921`**
(`@color/nitida_red`, `NITIDA_RED` in `DrawPreview`).
- Scatto: anello bianco + disco bianco (premuto: rosso); video: disco rosso, in registrazione quadrato rosso
  (`res/drawable/take_*_shutter*.xml`, `take_video_recording.xml`).
- Tasti foto↔video (`take_photo.xml`, `take_video.xml`, prima PNG blu): cerchio scuro, anello sottile, simbolo bianco.
  Scorciatoie del launcher (`shortcut_*.xml`): fondo scuro invece del blu.
- Scritte sul mirino (`DrawPreview`): ISO/tempo, batteria, posizione, volti in bianco (erano giallo/verde);
  grigio = in regolazione (esposizione, messa a fuoco); rosso = errore, batteria scarica, registrazione.
- Impostazioni e dialoghi (`values/styles.xml`): sfondo `#0D0D0D`, accento rosso (era il verde acqua di AppCompat).
- Le icone dei controlli (flash, impostazioni, …) restano quelle bianche Material di Open Camera.

## Cosa aggiunge

| Dove | Cosa |
|---|---|
| `app/src/main/cpp/nitida/` | Pipeline C++17 portabile (niente dipendenze Android) |
| `app/src/main/cpp/jni_bridge.cpp` | JNI → `NitidaNative.processBurst()`, scrive in una `Bitmap` RGBA |
| `NitidaProcessor.java` | Metadati Camera2 → pipeline; rotazione come i pixel del JPEG; DNG di debug |
| Modalità foto **Nitida** | `MyApplicationInterface.PhotoMode.Nitida`: segue il percorso «batch» della modalità NR |
| `CameraController2.setBurstNitida()` | Raffica di 8 frame RAW+JPEG, lens shading map ON, esposizione notte |
| `ImageSaver` `ProcessType.NITIDA` | Elabora, salva `*_NITIDA.jpg` con l'EXIF del primo JPEG; se fallisce salva il JPEG della fotocamera |
| `nitida/superres.cpp` | Zoom con super-risoluzione multi-frame (`processBurstZoom`) |
| `tools/desktop/` | Lettore DNG + `nitida-desktop`: stessa pipeline sul PC, per la taratura; `nitida-synth` (test oggettivo della super-risoluzione), `nitida-distfit` (stima della distorsione contro l'app del produttore) |

Default cambiati rispetto a Open Camera: **API Camera2** (`CameraAPIPreferenceDefault`; con la Camera1
la modalità Nitida non compare, niente RAW) e **modalità foto Nitida** dove è supportata (`getPhotoMode()`).

## Pipeline (`processBurst`)

1. **Riferimento**: il più nitido dei primi 3 frame.
2. **Allineamento** (HDR+): piramide di grigi a mezza risoluzione, 4 livelli (fattori 2/4/4), ricerca a tile
   L2 ai livelli grossi (±4) e L1 al più fine (±1); tile 16×16 con passo 8, uguale alla griglia di fusione.
3. **Calibrazione del rumore per raffica**: confronto riferimento/frame adiacente allineato su blocchi 8×8,
   mediana per fascia di luminosità, regressione `var = S·x + O`. **Necessaria**: il profilo di rumore
   dichiarato dal 2a è 3-300 volte troppo basso (misurato il 15 dic 2026); con quello la fusione scartava il 47%.
4. **Fusione**: Wiener a coppie nel dominio DFT (tile 16×16, 4 piani CFA), poi Wiener spaziale leggero,
   overlap-add con finestra coseno rialzato. Campionamento a specchio fuori bordo (il clamp creava strisce).
5. **Sviluppo**: pixel caldi → WB + clip luci → lens shading (mappa 17×17 della cattura) → demosaic
   Malvar-He-Cutler → ForwardMatrix (D65) → sRGB lineare → esposizione automatica sul log-average
   (le scene buie restano un po' scure) → tone mapping locale (fusione Mertens di 3 esposizioni sintetiche
   a 1/8 di risoluzione, applicata come mappa di guadagno) → roll-off luci → sRGB + curva S + saturazione →
   clarity a ~20 px + nitidezza, dosate dal **rumore residuo reale** → riduzione del rumore cromatico.

Esposizione (controller, `takePictureBurst`):
- **notte**: se l'anteprima è ≥ 1/40 s e l'ISO > 2× il minimo, ogni frame dura fino a 4× (max 1/8 s) con ISO
  ridotto in proporzione;
- **protezione luci**: con ISO dell'anteprima ≤ 4× il minimo la raffica è sottoesposta fino a −1 EV (−1 all'ISO
  minimo, 0 a 4×). La luminosità la rimette il tone mapping, le luci le salva la fusione delle esposizioni
  sintetiche. L'EV effettivo passa all'elaborazione da `CameraController.getNitidaCaptureEv()`.

## Luce del giorno (16 dic 2026)

Il bersaglio d'esposizione fisso (0,11, tarato sugli interni serali) faceva uscire una stanza di giorno con finestra
**~0,4 EV più scura** dell'app Nothing e con le ombre chiuse (stesso bilanciamento del bianco: R/B 1,22 contro 1,21).
Ora lo sviluppo dipende dalla **luminanza della scena** `key × 100 / (ISO × tempo)`, che non dipende da come l'AE ha
impostato la raffica (misurata: buio 0,001, interni serali fiochi 0,003, interno serale illuminato 0,095, stanza di
giorno con finestra 1,4). Fattore giorno `dayT` = 0 fino a 0,1, 1 da 1,0 in su (scala logaritmica); in mezzo ogni
valore sfuma da quello notturno a quello «giorno» (`Params::day*`):

| | notte (come prima) | giorno |
|---|---|---|
| bersaglio d'esposizione | 0,11 | `dayKey` 0,21 |
| centro della fusione delle esposizioni (gamma 2,2) | 0,5 | `dayMid` 0,58 |
| limite luci (p99,5 portato a) | 0,9 | `dayHighlight` 0,55 |
| ombre (`shadowsBoost`) | 0,8 | `dayShadows` 1,2 |
| contrasto (curva S) | 0,45 | `dayContrast` 0,35 |

Alzare solo l'esposizione non bastava: la mediana si fermava a ~134 (la fusione Mertens porta ogni zona al grigio
medio, i muri chiari restavano «medi») e le luci bruciavano. Risultato sulla stanza (percentili di luminanza
p1/p10/p50/p90/p99): Nitida prima 20/41/113/159/208, **dopo 33/70/145/182/221**, Nothing 32/65/149/185/213; la
finestra conserva gli alberi dietro la tenda (Nothing la lava), le ombre tengono il colore con un po' di grana in più.

**Cielo coperto** (stesso giorno, balcone, alberi contro il cielo): il cielo usciva bianco (4-10% di pixel ≥ 250 contro
0,3-0,5% di Nothing) anche se il RAW non era bruciato. La fusione delle esposizioni lavora su zone ampie: il cielo fra i
rami scuri riceveva ~3× di guadagno; clarity e nitidezza aggiungevano aloni bianchi. Di giorno ora: guadagno di ogni
blocco 8×8 limitato dal suo pixel **più chiaro** (`dayGainCap` 1,0, massimo su 3×3 blocchi), clarity e nitidezza non
schiariscono i pixel già vicini al bianco, spalla morbida sulle luci (`dayKnee` 0,75). Bruciato: balcone A 4,2% → 0,3%,
balcone C 1,9% → 0,03% (mediana 121 contro 122 di Nothing); finestra e volto invariati salvo i bianchi bruciati in meno.
Nota per il tool: le raffiche con la protezione luci vanno rielaborate con `--ev -1` (lo dice il guadagno nel log).
Verificato che con i valori «giorno» uguali a quelli notturni l'uscita è identica allo scatto originale: sotto
luminanza 0,1 non cambia nulla. Il log dell'elaborazione ha la riga `scene lum=… day=… target=…`.
Dati e script: `tools/taratura/<data>-<scena>/` (raffica DNG, JPEG Nitida e Nothing), `tools/taratura/stats.py`; tutte le raffiche di debug scattate dal 15 al 16 dic sono in `tools/taratura/archivio-telefono/<data_ora>/` (DNG + log, non versionate);
opzioni `--daykey --daymid --dayhl --dayshadows --daycontrast` di `nitida-desktop`.
**Pelle** (stesso giorno, volto a luce mista della stanza): con la saturazione globale 1,25 la pelle usciva
arancio-rossa (guancia RGB 181/109/73 contro 173/110/82 di Nothing). Ora le tinte della pelle (tonalità ~15-45°, R > G > B,
croma moderata) ricevono `skinSaturation` 1,0 al posto di 1,25, con un passaggio morbido: guancia 174/111/80.
Arancioni saturi (cuscino) restano saturi; sulla scena della finestra la differenza media è di 1-2 livelli su 255.
Riverificato sul telefono con una nuova coppia Nitida/Nothing (12:50, `tools/taratura/20261216-volto-2/`).
In tutte e due le coppie col volto i bianchi di Nitida sono più alti (p99 ~240 contro 213-224 di Nothing) senza bruciare
(clip ~0,3%): da rivedere su altre scene prima di correggere, l'app Nothing stessa varia di 17 livelli di mediana fra due scatti.

Tarato su scene interne (finestra con lente sporca segnalata dall'app Nothing, volto): mancano esterni e cielo.
**Crash uscendo dall'app durante l'elaborazione** (16 dic 2026, tre crash SIGSEGV in `libnitida.so`, thread ImageSaver,
12:47 e 13:03 ×2): uscendo dall'app Open Camera chiude la fotocamera e con `closePictureImageReader()` anche il lettore
RAW; `ImageReader.close()` libera la memoria di tutte le sue `Image`, anche di quelle che la pipeline C++ sta leggendo.
Si perdevano lo scatto in corso e quelli in coda; se l'elaborazione finiva per caso, i DNG di debug uscivano da 0 byte.
Correzione: `RawReaderRef` (conteggio delle `RawImage` aperte per lettore): il lettore RAW si chiude quando l'ultima
`RawImage` viene chiusa, con chiusura forzata dopo 60 s come rete di sicurezza; `clearPending()` ora chiude le RAW
scartate, e la lista delle raffiche viene svuotata subito dopo la consegna all'elaborazione.
Verificato sul telefono il 16 dic alle 14:03 e 14:04: scatto Nitida, Home dopo 2 s (e una seconda volta con due tocchi ravvicinati). Nessun SIGSEGV, JPEG salvato a app chiusa, 8 DNG da 25 MB. Il secondo tocco ravvicinato non produce una seconda foto: probabilmente Open Camera ignora lo scatto mentre la raffica è in corso (comportamento originale, non verificato).

## Zoom: super-risoluzione multi-frame (`processBurstZoom`)

Il RAW è sempre a pieno sensore: lo zoom scelto (`CONTROL_ZOOM_RATIO` × `SCALER_CROP_REGION` del risultato) diventa
un ritaglio del RAW (`NitidaProcessor.zoomRequest`), reso fino a 2× i pixel del ritaglio. Prima di questo lo zoom
in modalità Nitida veniva ignorato (la foto usciva a 1x).

1. Allineamento come sopra, poi raffinamento sub-pixel Lucas-Kanade **su un grigio leggermente sfocato**
   (sul grigio grezzo il LK si aggancia ai pixel interi e l'aliasing del mosaico lo sposta di decimi di pixel).
2. **Modello affine robusto** per frame (IRLS sulle tile, pesate per confidenza) + mediana dei residui su 7×7 tile:
   le stime della singola tile sono troppo rumorose, il movimento della mano è quasi tutto globale.
3. Peso di robustezza per tile sul residuo di blocchi 4×4 (l'aliasing si media, il movimento vero no).
4. **Splat** di ogni campione RAW di ogni frame nella sua posizione sulla griglia d'uscita, gaussiana per canale
   (σ 0,25 px RAW sul verde, 0,35 su rosso/blu), con il demosaic del riferimento come prior debole.
5. Sviluppo con `finishRgb`: esposizione calcolata sull'**intera scena** (1x e 2x escono uguali), raggi dei
   filtri scalati con lo zoom.

Due casi in cui **non conviene** e si fa la fusione 1x + ricampionamento bicubico del ritaglio:
- **poca luce**: rumore relativo del singolo frame > 0,15 (calibrato sulla raffica); al buio il Wiener vince;
- **telefono fermo** (cavalletto, appoggiato): la super-risoluzione vive del tremolio della mano. Copertura
  sub-pixel (distanza media della griglia 4×4 nella cella CFA 2×2 dal frame più vicino) > 0,45 px RAW.
  Nel test: tremolio ±2 px → 0,31; ±0,5 → 0,40 (vince); ±0,25 → 0,52 (perde); fermo → 0,70.

Misure con `nitida-synth` (verità nota: un'immagine nitida, 8 mosaici Bayer a metà risoluzione con spostamenti
casuali e rumore del 2a; PSNR contro l'originale):

| scena | demosaic + bicubico | fusione 1x + bicubico | super-risoluzione |
|---|---|---|---|
| luminosa | 27,9 dB | 28,1 dB | **29,1 dB** |
| luce ×0,1 | 25,9 | 27,7 | 27,8 |
| luce ×0,03 | 22,0 | **26,6** | 24,3 → si usa la fusione |

Con gli spostamenti veri (oracolo) si arriva a ~29,1 dB anche con 8 frame: l'allineamento è il collo di bottiglia.
Sul soggiorno reale il guadagno si vede sulle trame (tessuto della tenda), meno sul testo, limitato dalla
messa a fuoco della scena.

## Tempi misurati (2a, 8 frame 12,5 MP)

Circa 6-7,5 s dopo lo scatto (allineamento ~1,1 s, fusione ~3,6 s, sviluppo ~2-3 s). Sul PC (20 thread) ~1,2 s.
Zoom: ~10 s sul telefono nella prima versione (splat 7 s), poi splat ottimizzato (tabella della gaussiana,
limiti di flusso per frame, lens shading precalcolato: sul PC da 840 a 360 ms). In poca luce ~8,6 s (fusione 1x +
ricampionamento). Da rimisurare sul telefono di giorno.

## Velocità (16 dic 2026)

Misurata sul telefono con lo stesso programma del PC compilato per arm64 (`make -C tools/desktop nitida-android`,
poi `adb push` in `/data/local/tmp` e lancio da `adb shell` sulle raffiche di `tools/taratura/`), confrontando
l'immagine prima/dopo a ogni passo. Elaborazione di una raffica da 8: **5,3 s → 2,8 s**; nell'app, con lo
schermo acceso, ~7 s → **~4 s** (scatti delle 14:51). Se l'app va in secondo piano Android la sposta sui core
lenti e la stessa raffica dura 15-17 s.
- Fusione 1,8 → 0,8 s: due piani CFA della stessa riga in una sola FFT complessa (separati per simmetria
  coniugata, una sola FFT inversa per entrambi), FFT 16 punti radix-4 a coefficienti fissi (1,9 → 1,2 µs per
  16×16), lettura diretta delle tile interne (lo specchio solo ai bordi). Uscita identica bit per bit.
- Allineamento 1,1 → 0,7 s: spostamenti provati dal più vicino alla stima, distanza interrotta appena supera
  la migliore. Uscita identica.
- Sviluppo 1,95 → 1,0 s: passata verticale delle sfocature a strisce di colonne (prima colonna per colonna:
  un accesso fuori cache a ogni pixel), crominanza denoisata a metà risoluzione (4:2:0), sfocatura da 20 px
  della clarity a un quarto di risoluzione. Differenza dall'uscita precedente: PSNR 51-55 dB, nessuna
  differenza visibile nei ritagli dove è massima.

Durante l'elaborazione il pulsante di scatto è grigio con un arco bianco che gira
(`take_photo_shutter_busy.xml`, stato `activated`, `MainActivity.updateNitidaBusy()`): un secondo tocco
viene ignorato (una raffica alla volta, i RAW restano aperti finché non è fusa) e adesso si vede perché.

## Interfaccia (16 dic 2026, pomeriggio)

- **Tieni fermo**: durante la raffica (~1 s) il mirino mostra «Tieni fermo» grande al centro con una barra dei
  frame catturati (`DrawPreview`, ramo Nitida prima di quello «Acquisizione»). A raffica finita una vibrazione
  breve (`HapticFeedbackConstants.CONFIRM`), poi il pulsante grigio con l'arco che gira finché la foto è pronta.
- **Mirino pulito di default**: ora, spazio libero, ISO/tempo spenti (`DrawPreview`, e i `defaultValue` degli
  XML); niente badge «RAW» in modalità Nitida (il RAW è interno, si salva un JPEG); blocco esposizione nascosto.
  Restano compensazione dell'esposizione, menu (con il flash) e impostazioni. Tutto riattivabile.
- **Primo avvio**: testo Nitida (raffica, tieni fermo, pulsante che gira, GPLv3 su Open Camera) e pulsante
  «Pagina del progetto» → `https://github.com/MrcChz/Nitida` al posto dell'aiuto online di Open Camera
  (`nitida_intro_text`; il vecchio `intro_text` resta nelle traduzioni ma non è più usato).
- **Pulsante 0,6x**: icona «0.6×» con il segno «apre altrove» (`tools/icon/make_ultrawide.py`) e descrizione
  per l'accessibilità: non sembra più uno zoom di Nitida.
- **Impostazioni**: sezione «Nitida» in cima. **Stile** Naturale / Standard / Incisivo (`preference_nitida_look`,
  forza 0,6 / 1 / 1,35 passata al nativo, `nitida::applyLook()`: scala saturazione, contrasto, clarity,
  nitidezza; `--look` nello strumento da PC), la raffica RAW di debug (spostata qui dalle impostazioni foto), la
  pagina del progetto. Niente interruttore per la protezione luci: è automatica e spegnerla peggiora solo.
  Verificato sul telefono: testo di avvio, «Tieni fermo», mirino, sezione impostazioni. Gli stili sono provati
  sul PC (finestra, volto); che la scelta arrivi al nativo nell'app non è ancora verificato con uno scatto.

## Build e prova

```sh
# APK (Gradle in un'unità systemd con limite di memoria, per non saturare la RAM della macchina)
systemd-run --user --collect --wait --unit=nitida-build --working-directory="$PWD" -p MemoryMax=6G \
  --setenv=JAVA_HOME=$HOME/jdk --setenv=PATH="$HOME/jdk/bin:$PATH" /bin/sh -c './gradlew assembleDebug --no-daemon'
adb install -r app/build/outputs/apk/debug/app-debug.apk

# Taratura sul PC
make -C tools/desktop
tools/desktop/nitida-desktop [--contrast 0.45 --sat 1.25 --sharpen 1.3 --clarity 0.5 --zoom 2 ...] out.ppm burst_*.dng

# Test oggettivo della super-risoluzione (variabili: SG/SRB sigma, DARK, ORACLE, FORCEW, NOAFFINE, TOL)
make -C tools/desktop nitida-synth && tools/desktop/nitida-synth verita.ppm 8 1
# Distorsione contro l'app del produttore (stessa scena, stesso orientamento)
make -C tools/desktop nitida-distfit && tools/desktop/nitida-distfit nitida.ppm oem.ppm [k1 k2]
# Tempi sul telefono: lo stesso programma per arm64
make -C tools/desktop nitida-android && adb push tools/desktop/nitida-android /data/local/tmp/
```

DNG di debug: interruttore in **Impostazioni → Impostazioni Foto → «Nitida: conserva la raffica RAW (debug)»**
(`preference_nitida_save_dng`, spento di default). Ogni raffica finisce in
`/sdcard/Android/data/io.github.mrcchz.nitida/files/nitida-dng/` (8 DNG da 25 MB + log): **va spenta** quando non serve.

## Limiti noti / da fare

- **Distorsione dell'obiettivo** non corretta, di proposito: `LENS_DISTORTION` del 2a è un segnaposto e la
  stima contro l'app Nothing (`nitida-distfit`) non è stabile. 15 dic, soggiorno: k1 ≈ 0,013 (angoli 1,2% più
  dentro), guadagno di correlazione minimo, peggiora su un'altra coppia. 16 dic, coppie di giorno: finestra in
  controluce (scena ferma, correlazione 0,947) k1 ≈ 0,003-0,0045, cioè 0,3% agli angoli; balcone A k1 0,07 ma
  falsato da rami mossi e inquadratura ruotata di 4°; balcone C inutilizzabile (inquadrature diverse). La
  distorsione della principale è al più dell'ordine dell'1%: correggerla solo con una facciata dritta, ferma,
  scattata con le due app dallo stesso punto.
- Solo fotocamera principale: grandangolo (id 2) e camera logica 0,6-10x (id 4) sono `SYSTEM_CAMERA`.
  Senza root non c'è modo (provati `pm grant`, `setprop vendor.camera.aux.packagelist`): **deciso niente root**.
  Ripiego: il pulsante multi-camera di Open Camera, quando non ci sono altre camere posteriori visibili e
  `com.nothing.camera` è installata, mostra «0.6x» e apre l'app Nothing (`MainActivity.ultraWideHandOffOnly()`).
  L'app Nothing si apre a 1x: lo 0,6x va scelto lì.
- Protezione luci (−1 EV in buona luce) **non ancora verificata con la luce del giorno**: di sera non scatta.
- Super-risoluzione verificata sul telefono solo da capo a fondo (scatto serale prima della soglia di rumore);
  la resa vera va guardata di giorno.
- Taratura fatta solo su scene interne serali e buio quasi totale; **manca la luce del giorno**.
- Nessuna interfaccia per i parametri di sviluppo (`preference_nitida_ev` esiste ma non ha una voce: la
  compensazione dell'esposizione di Open Camera agisce già sulla raffica tramite l'AE dell'anteprima).
