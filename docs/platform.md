# gStack Platform Tasarımı

Kapsam: SDR erişimi, gerçek zaman altyapısı, ortak kütüphane, SIMD, derleme, test, kod standardı ve dizin ağacı. L1 `phy.md`, L2/L3 `ran-protocols.md`, çekirdek ağ `core-network.md`, IMS `ims.md` belgesindedir.

Hedef makineler: birincisi i7-1355U dizüstü (x86-64), ikincisi Jetson Orin NX 16 GB (aarch64). Bu belgenin donanım değerleri birincisine aittir; ikincisinin JetPack, çekirdek yerleşimi, CUDA ve çapraz derleme ayrıntıları `orin-nx.md`'dedir.

Gösterim:
- `[B206]` gibi kısaltmalar Bölüm 11'deki kaynak listesine bağlıdır.
- **hesap**: verilen formülle bulunan değer. **ölçüm**: bu makinede 2026-12-23'te ölçülen değer; koşul ve komut Ek A'dadır. **hedef**: henüz ölçülmemiş tasarım hedefi. **karar**: tasarım seçimi.

---

## 1. SDR: USRP B206mini-i

### 1.1 Donanım sınırları

| Özellik | Değer | Kaynak |
|---|---|---|
| Kanal | 1 TX + 1 RX, ayrı ayrı ayarlanabilir | [B206] Tablo 5 |
| RF aralığı | 70 MHz – 6 GHz | [B206] Tablo 5 |
| Analog bant genişliği | en çok 56 MHz | [B206] Tablo 5 |
| Azami I/Q örnekleme hızı | 61,44 MS/s | [B206] Tablo 6 |
| ADC / DAC çözünürlüğü | 12 bit / 12 bit | [B206] Tablo 6 |
| FPGA | Spartan-6 XC6SLX150 | [B206] Tablo 5 |
| Ana saat (MCR) aralığı (B200 serisi) | 5 – 61,44 MHz; 56 MHz üstü önerilmez; MCR, örnekleme hızının tam katı olmalı | [UHD-B200] "Changing the Master Clock Rate" |
| Bağlantı | USB 3.0, USB Type-C | [B206] Tablo 1, 5 |
| Besleme | 5 V, en çok 0,9 A (USB'den) | [B206] Tablo 5, 10 |
| TX azami güç | 70 MHz–4 GHz: 16,06 dBm; 4–5,9 GHz: 9,16 dBm | [B206] Tablo 7 |
| RX gürültü sayısı | 2–4 GHz: 8,47 dB (yalnız kart sürümü) | [B206] Tablo 8 |
| RX azami giriş | TRX ve RX2: −15 dBm | [B206] Tablo 11 |
| Kazanç aralığı | RX 76 dB, TX 89,8 dB | [UHD-B200] "Frontend gain" |
| Referans girişi | Tek SMA (REF): 10 MHz **veya** PPS | [B206] Tablo 1 |
| Dahili GPSDO | Yok (mini modellerde `_gpsdo_capable = false`) | [UHD-SRC] `b200_impl.cpp` |
| Referans saat doğruluğu | Belgede verilmiyor; B200mini ailesi için ±2,0 ppm | [B200mini] |
| Asgari UHD | 4.9 | [B206] "Conditions", [UHD-B200] "Install and Setup" |
| Kurulu UHD | 4.11.0.0; B206mini desteği var, FPGA imajı `usrp_b205mini_fpga.bin` kurulu | ölçüm A.1; [UHD-SRC] `b200_iface.hpp` |

### 1.2 Örnekleme, ana saat, tel biçimi

| | 20 MHz hücre | 40 MHz hücre | Dayanak |
|---|---|---|---|
| N_RB (30 kHz) | 51 | 106 | [104] Tablo 5.3.2-1 |
| İşgal edilen bant | 18,36 MHz | 38,16 MHz | hesap: 12·N_RB·30 kHz |
| **Örnekleme hızı** | **23,04 MS/s** | **46,08 MS/s** | karar; `phy.md` 1.2 ile aynı |
| FFT boyu | 768 | 1536 | hesap: fs/30 kHz |
| CP (l = 0 / diğer) | 66 / 54 örnek | 132 / 108 örnek | hesap: (144κ/2+16κ)·Tc·fs ve (144κ/2)·Tc·fs, [211] 5.3.1, 4.1 |
| Slot (0,5 ms) | 11 520 örnek | 23 040 örnek | hesap: fs·0,5 ms |
| **MCR** | **46,08 MHz** | **46,08 MHz** | karar: iki hücrede aynı saat zinciri; oran 2 ve 1 |
| **Tel biçimi** | **sc16** (4 bayt) | **sc12** (3 bayt) | karar, gerekçe aşağıda |
| **Paket (`spp`)** | **1920 örnek** | **2560 örnek** | karar: slotun tam böleni |

USB yükü (hesap; VRT başlığı 16 bayt; `recv_frame_size` = `send_frame_size` = 8176 bayt: [UHD-SRC] `b200_io_impl.cpp`, `vrt_if_packet.hpp`):

| fs, biçim | `spp` | Paket/slot | Paket süresi | Paket boyu | RX + TX aynı anda | Veri yolu kullanımı |
|---|---|---|---|---|---|---|
| **23,04 sc16** | 1920 | 6 | 83,3 µs | 7696 B | 184,7 MB/s | %46 |
| 23,04 sc12 | 2304 | 5 | 100,0 µs | 6928 B | 138,6 MB/s | %35 |
| 46,08 sc16 | 1920 | 12 | 41,7 µs | 7696 B | 369,4 MB/s | %92 |
| **46,08 sc12** | 2560 | 9 | 55,6 µs | 7696 B | 277,1 MB/s | %69 |

- "Veri yolu", FX3 ile FPGA arasındaki ortak yoldur: 32 bit, iki yönde aynı hat (`inout [31:0] gpif_d`), 100 MHz ([UHD-SRC] `gpif2_slave_fifo32.v`, `timing.ucf`). Üst sınır hesap: 4 bayt · 100 MHz = 400 MB/s, RX ve TX toplamı.
- 40 MHz'de sc16, yolun %92'sini kullanır ve pay bırakmaz; bu yüzden sc12 seçildi. ADC/DAC 12 bittir ([B206]).
- **Paket hizası:** UHD varsayılan `spp`'yi çerçeve boyundan hesaplar (sc16 2040, sc12 2720; [UHD-SRC] `b200_io_impl.cpp` 447). Bu değerler slotu tam bölmez: slotun son örneği, sonraki slotun örnekleriyle aynı pakette kalır ve en çok bir paket süresi (59 / 88,5 µs) geç gelir. `spp` akış argümanı slotu tam bölen değere ayarlanır; akış slot sınırında başlatıldığından son paket slotla birlikte kapanır.
- UHD sınırındaki biçim `cs16`'dır (`phy.md` 7 ile aynı).

**Biçim dönüştürme** (ölçüm A.8; bir slot = 23 040 örnek, 2560'lık paketler; süre = çevrim / 1,5 GHz, E çekirdek):

| Yön | UHD'nin SSSE3 çekirdeği | Kendi AVX2 çekirdeğimiz |
|---|---|---|
| RX `sc12 → sc16` | 52,6 bin çevrim, 35,0 µs | 20,7 bin çevrim, 13,8 µs |
| TX `sc16 → sc12` | 97,9 bin çevrim, 65,3 µs | 18,1 bin çevrim, 12,1 µs |

- UHD çekirdeği sabitlenmiş frekansta 40 MHz slotunun %20'sini tüketir ve TX'te 2.6'daki 60 µs'lik adıma sığmaz. **Karar:** `src/radio/uhd/` kendi dönüştürücümüzü içerir (`sc12_avx2.cpp`; Orin NX için `sc12_neon.cpp`) ve `uhd::convert::register_converter` ile UHD'nin üstünde öncelikle kaydedilir. Kayıt, süreçteki **ilk UHD çağrısıdır**: dönüştürücü tablosu kilitsiz bir sözlüktür ve seçim, akış nesnesi kurulurken bir kez yapılır ([UHD-SRC] `convert_impl.cpp`). Taslak, 2560 rastgele örnekte UHD ile bit bit aynı çıktıyı verdi ve kayıttan sonra UHD tarafından seçildi (ölçüm A.8).
- `uhd::convert::converter` yıkıcısı kitaplıktan dışa aktarılmaz; tanımı bu dosyada verilir (ölçüm: aksi durumda bağlama hatası).
- sc16 (20 MHz) UHD'nin kendi çekirdeğiyle kalır: slot başına RX 4,0 µs, TX 4,1 µs (ölçüm A.8).

### 1.3 UHD akış kullanımı

Aygıt ve akış argümanları (karar):

```
aygıt:    type=b200,master_clock_rate=46.08e6,num_recv_frames=64,num_send_frames=48
RX akışı: cpu_format=sc16, otw_format=sc12|sc16, spp=2560|1920
TX akışı: cpu_format=sc16, otw_format=sc12|sc16, underflow_policy=next_packet
```

- `num_recv_frames=64`: 40 MHz'de 3,56 ms, 20 MHz'de 5,33 ms tampon (hesap: 64 · paket süresi). Varsayılan 16'dır ([UHD-SRC] `b200_impl.cpp`).
- `num_send_frames=48`: 40 MHz'de 2,67 ms (hesap). Slot en erken havadan 1,2 ms önce verilir ve önceki slotun 0,5 ms'si de yoldadır (2.6): en çok 1,7 ms. `send()` normal çalışmada bloklamaz.
- Toplam 0,92 MB (hesap: 112 · 8176), `usbfs_memory_mb` = 16 sınırının altındadır (ölçüm A.1).

**RX**
- Sürekli akış: `STREAM_MODE_START_CONTINUOUS`, `stream_now=false`, `time_spec` = ilk RX slotunun başı (2.5 zaman ekseni).
- **İlk örneğin zamanı istenen an değildir.** `START` T tikinde tetiklenir, ilk paketin `time_spec`'i T + k0'dır; UHD bunu düzeltmez.
  - 40 MHz'te (desimasyon 1) k0 = 7 tik = 7 örnek (hesap: `new_rx_control.v` durum geçişi 1 + `ddc_chain.v` çıkış yazmacı 1, `clip_reg` 1, `strobe_scaled` 1, `clip_reg` 1, `round_sd` 2).
  - 20 MHz'te araya `hbdec1` süzgeci girer. Gecikmesi kaynaktan okunamaz (hazır blok) ve süzgeç `run` ile sıfırlanmaz: k0, akıştan akışa 1 tik (yarım örnek, 21,7 ns) değişebilir.
  - **Karar:** `start()` önce kısa bir deneme akışıyla k0'ı ölçer (0–64 tik dışında ise hata), sonra asıl `START`'ı hedef − k0'a verir. Asıl akışın ilk `time_spec`'i `rx_base` olur; hedeften farkı 1 tikten büyükse akış yeniden başlatılır.
  - Boşluk denetimi yalnızca `rx_base`'e göredir: n. paketin beklenen zamanı `rx_base` + n · `spp` · oran, tam sayı tik. Sabit fark bu yüzden boşluk sayılmaz. Kalan ≤ 1 tik düzeltilmez: TA adımının (260,4 ns, `phy.md` 1.4) %8'idir.
- `recv()` her çağrıda tam bir paket (`spp`) ister ve doğrudan örnek halkasına (`rx_samples`, 3.5) yazar: USB tamponundan halkaya tek dönüştürme geçişi vardır, ara kopya yoktur. Dönen `time_spec` örnek sayısına çevrilir ve beklenenle karşılaştırılır.
- `recv()` zaman aşımı sabit değildir: sıradaki slot tikinin son anına (slot sonu + 250 µs, 2.6) kadar verilir. Veri gecikse de `radio-rx` tiki zamanında üretir.
- RX akışı DL slotlarında da açık kalır: hücrenin zaman tabanı RX örnek sayacıdır.

**TX**
- Her `send()` `has_time_spec=true` ile, `spp` uzunluğunda parçalarla yapılır. UHD zaman damgasını paket başına ilerletir ([UHD-SRC] `super_send_packet_handler.hpp`).
- Bitişik DL slotları tek burst'tür: ilk çağrı `start_of_burst`, son çağrı `end_of_burst`.
- `underflow_policy=next_packet`: FPGA, hata sonrası bir sonraki paketin zaman damgasını bekler ([UHD-SRC] `new_tx_control.v`). Akış kendiliğinden hizalanır, kayıp paket süresiyle sınırlı kalır.
- FPGA paket zamanını yalnızca burst başında ve hatadan sonra denetler; burst içinde ardışık paketler zaman karşılaştırmasız yayınlanır (`new_tx_control.v`, `ST_SAMP0/1`). Zamanı geçmiş **her paket** ayrı bir `TIME_ERROR` üretir: 40 MHz'de tek geç slot 9'a kadar olay demektir.
- **Hatadan sonra FPGA bir paket yutar.** `ST_ERROR`, önündeki ya da sonra gelen ilk paketi sonuna kadar okuyup atar ve olay üretmez (`new_tx_control.v`). Sonuçları:

| Durum | Olay | Kaybolan |
|---|---|---|
| Paket zamanından sonra geldi, burst başı | Paket başına `TIME_ERROR` | O paketler |
| Burst içinde art arda k paket geç geldi | İlki için `UNDERRUN` (kendisi olaysız yutulur), kalan k − 1'i için `TIME_ERROR` | O k paket |
| Burst içinde slot hiç gönderilmedi | `UNDERRUN` | O slot **ve sonraki slotun ilk paketi** (2560 / 1920 örnek) |
| Paket USB'de kayboldu | Sonraki pakette bir sıra hatası | Kaybolan ve sonraki paket |
| Burst'ün `end_of_burst` taşıyan son paketi yayınlanmadı | Yukarıdakiler; `burst_ack` gelmez. USB'de kaybolduysa: sonraki burst'ün paketi zaten kuyruktaysa sıra hatası (3.5 akışında olağan durum: DL'siz slotlar ve burst payı beklemeden gönderilir), kuyruk boşsa `UNDERRUN` | Geç geldiyse yalnız kendisi; kaybolduysa sonraki burst'ün ilk paketi de |

- **Karar: geç kalan slot yalnız kendini kaybettirir** (`Radio` sözleşmesi, 3.1). `transmit`, burst içinde `late` dönerken UHD sürücüsü slotun yerine T(n) damgalı, `end_of_burst` taşıyan **tek örneklik sıfır paketi** gönderir. Zamanında varırsa burst onunla kapanır (`burst_ack`); `UNDERRUN`'dan sonra varırsa yutulan paket o olur. İki durumda da slot n + 1 yeni burst'tür: sürücü onu `tx_lead` kadar sıfır örnekle T(n + 1) − `tx_lead`'de başlatır ve slot ilk örneğinden yayınlanır. Pay olmasaydı verici geçişi (≤ 10 µs) slotun ilk sembolüne düşerdi.

**Burst sınırı ve anten anahtarı**
- Anten anahtarını FPGA'nın ATR mantığı `run_rx`/`run_tx` durumuna göre sürer ([UHD-SRC] `radio_legacy.v`, `gpio_atr.v`, `b200_impl.cpp` `update_atrs()`). Yazılım GPIO sürmez. Tek anten için RX anteni `TX/RX` seçilir: burst yokken TRX dinlenir, burst sırasında TRX yayındadır. `RX2` yapılandırmayla seçilebilir.
- `run_tx`, FPGA son örneği aldığı anda düşer; anten o anda RX'e döner ve `radio_legacy.v` 358–359, DUC çıkışını da `run_tx`'e bağlar. DUC, AD9361 filtreleri ve DAC'ta kalan örnekler kesilir. **Karar:** burst'e sıfır örneklerden pay eklenir:

| Pay | Değer | Sınır (hesap) |
|---|---|---|
| `tx_lead`: ilk DL örneğinden önce | 460 / 230 örnek (40 / 20 MHz) = 9,98 µs | Verici geçişi ≤ 10 µs ([104] Tablo 6.4.2.2-1). RX penceresi DL sınırından 13,02 µs önce biter; UL sonu ile anahtarlama arasında 140 örnek = 3,0 µs kalır |
| `tx_tail`: son DL örneğinden sonra | 460 / 230 örnek = 9,98 µs | S slotunda 4 boş sembol = 142,7 µs; UL'ye 142,7 − 13,0 − 10,0 = 119,7 µs kalır. `tx_tail` ≥ TX yolunun dijital gecikmesi olmalıdır; 3.4'teki ölçüm toplam gecikmeyi verir ve üst sınırdır |

- Burst sınırları slotun içeriğinden değil `TddPattern`'den açılışta hesaplanır: 7D1S2U'da burst, UL slotu 9'un son `tx_lead` örneğinde başlar, S slotunun 6. sembolünden `tx_tail` örnek sonra biter. Verisiz DL sembolleri burst içinde sıfır gönderilir; anahtarlama her periyotta aynıdır.

**Hata işleme**

Kayıp birimi olay değil **slottur**: aynı slota düşen tüm TX olayları `slot_lost_tx` sayacını bir artırır.

| Olay | Kaynak | Sayaç ve eylem |
|---|---|---|
| Sürücü slotu zamanında veremedi | `TxStatus::late`: T(n)'ye `tx_min_lead_us` = 100 µs'den az kaldı, slot gönderilmedi; burst içindeyse yalnız sonlandırma paketi gitti (yukarıda) | `tx_host_late`, `slot_lost_tx` |
| Geç paket FPGA'ya ulaştı (`EVENT_CODE_TIME_ERROR`) | `recv_async_msg` | `tx_late` (paket), `slot_lost_tx` (slot) |
| TX boşalması (`UNDERFLOW`, `UNDERFLOW_IN_PACKET`) | `recv_async_msg` | `tx_underflow`, `slot_lost_tx`; hizalama FPGA'da kendiliğinden olur |
| TX sıra hatası (`SEQ_ERROR*`) | `recv_async_msg` | `tx_seq_error`, `slot_lost_tx`; USB arızası şüphesi |
| RX taşması (`ERROR_CODE_OVERFLOW`, `out_of_sequence=false`) | `recv()` | `rx_overflow`; aşağıdaki yeniden hizalama |
| RX sıra hatası (`OVERFLOW`, `out_of_sequence=true`) | `recv()` | `rx_seq_error`; boşluk = yeni `time_spec` − beklenen, örnekler sıfırlanır, slotlar `lost_samples > 0` |
| Geç `START` (`ERROR_CODE_LATE_COMMAND`) | `recv()` | Akış **başlamaz**; FPGA boşta kalır ([UHD-SRC] `new_rx_control.v`, `IBS_LATECMD`). `rx_late_cmd`; aşağıdaki 4. adım |
| `ERROR_CODE_TIMEOUT` | `recv()` | Tik saatten üretilir (2.6); kesintisiz 100 ms sürerse "Yeniden başlatma" durumu |
| `uhd::io_error`, `usb_error` | her çağrı | "Yeniden başlatma" durumu |

**RX taşması ve yeniden hizalama.** UHD taşmayı `recv()` içinde işler: 1 ms boyunca paket gelmeyene kadar kuyruğu boşaltır, sonra akışı hemen, yani rastgele bir örnekten başlatır ([UHD-SRC] `b200_io_impl.cpp` 501–532, `rx_vita_core_3000.cpp` `handle_overflow`). Bu, paket hizasını bozar. **Karar:** `receive()` akışı slot sınırında yeniden başlatır. Adımların hepsi `radio-rx` thread'indedir:

| # | Adım | Süre sınırı |
|---|---|---|
| 1 | `STOP_CONTINUOUS` verilir | — |
| 2 | `end_of_burst`'e kadar paketler okunur ve atılır | 5 ms. Akış zaten durmuşsa (yeni taşma, geç komut) FPGA `STOP`'a hiçbir paketle cevap vermez, `end_of_burst` gelmez; süre dolunca 3. adıma geçilir |
| 3 | `START`, `first_rx` + m · `slot_samples` − k0'a verilir; m, sonucu şimdi + 1 ms'den ileride bırakan en küçük sayı | — |
| 4 | İlk paket beklenir, `rx_base` yenilenir, `restarted` dönülür | `LATE_COMMAND` gelirse akış başlamamıştır: **3. adım** 2, sonra 4 ms ileri tarihle yinelenir. Hedef + 2 ms'de hiçbir şey gelmezse akışın durumu bilinmez: **1. adıma** dönülür. Üçüncü başarısızlıkta `device_error` |

`first_rx` −N_TA'yı içerir (2.5): hedef, DL slot sınırı değil UL penceresinin başıdır. DL sınırına verilseydi örnekler 600 / 300 örnek kayar ve paketler slotu bölerdi.

Boşluk olağan durumda ≈ 3 ms (hesap: 1 boşaltma + 1 ileri tarih + ≤ 0,5 hizalama + durdurma), 6 slottur; her geç `START` 2 slot ekler, `end_of_burst` gelmezse 16 slottur (ölçüm A.16). Beklemeler tik sınırında bölünür: `receive()` `deadline_ns`'te `timeout` ile döner, sonraki çağrı kaldığı adımdan sürer; tikler `SlotClock`'tan üretilir (2.6). Yalnızca UHD'nin 1 ms'lik iç boşaltması bölünemez.

**Radyo durumu** (`radio-tx` hesaplar, `radio_state` metriği):

| Durum | Giriş | Eylem |
|---|---|---|
| Çalışıyor | — | — |
| Bozulmuş | 100 ms içinde ≥ 3 kayıp slot (TX) veya ≥ 1 RX taşması | İzleme bir kez dökülür (4.6), `warn` kaydı; `ran-cp` yeni UE kabulünü durdurur (`SetAdmission`, `ran-protocols.md` Bölüm 10). Yayın sürer. 1 s boyunca kayıp yoksa "Çalışıyor"a dönülür |
| Yeniden başlatma | 1 s içinde ≥ 50 kayıp slot, 100 ms verisizlik, `radio-rx`'in 6 slottan uzun gecikmesi (2.6) veya USB hatası | Hücre durdurulur (`PhyControlRequest::Stop`), aygıt kapatılıp açılır, akış aynı `SampleTime` ekseninde yeni slot sınırından başlatılır, hücre yeniden açılır. 60 s içinde 3. başarısızlıkta süreç hata koduyla çıkar, systemd yeniden başlatır. Yeniden başlatılan akışın 60 s dolmadan düşmesi de başarısızlıktır; ilk akışın düşmesi sayılmaz. Kaydın bitmesi (`stream_ended`) yeniden başlatılmaz |

Durum makinesi `src/gnb`'dedir (3.5).

**Aygıt çağrılarını yapan thread'ler**

| Çağrı | Thread |
|---|---|
| `make`, akış kurma, `Radio::start` / `stop` içindeki `START` / `STOP` | Kurulum thread'i; `radio-*` thread'leri dururken |
| `recv()`; çalışırken yeniden hizalamanın `STOP` / `START`'ı (`issue_stream_cmd`) | `radio-rx` |
| `send()` | `radio-tx` |
| `recv_async_msg`, `ref_locked`, `lo_locked`, kazanç | `radio-evt` |

- `STOP`/`START`'ı `radio-rx` verir, çünkü UHD aynı komutu taşmada zaten `recv()` içinden verir; ikinci bir thread sırayı bozardı. Komut 3 yazmadır ve kontrol kanalı en çok 3 cevapsız yazmaya izin verir; sonrakinde cevap beklenir ([UHD-SRC] `b200_radio_ctrl_core.cpp`). Cevap 2 s'de gelmezse UHD istisna atar: `device_error`.
- Neden: `recv_async_msg`'in okuduğu kuyruk ile libusb'nin aktarım listesi (`flying_transfers_lock`, [LIBUSB]) UHD'nin F95 thread'leriyle ortak kilit kullanır. Kilidi tutan thread normal öncelikli olsaydı CPU 8–9'da kesilir ve F95 thread'i onu beklerdi. **Karar:** `radio-evt`, F94 ile aynı CPU 4'te çalışır; kilidi tutarken onu yalnızca F95 kesebilir, o da kilitte uyuyunca CPU'yu geri verir. Bekleme, kritik bölgenin süresiyle sınırlıdır.
- `get_time_now()` USB üzerinden kayıt okur ([UHD-SRC] `time_core_3000.cpp`); yayın yolunda çağrılmaz. Zaman kestirimi `SlotClock` ile yapılır (2.5).
- UHD istisna atar; istisnalar sürücü sınırında yakalanıp `RxStatus`/`TxStatus`/`Error`'a çevrilir.

### 1.4 Harici saat

- NR baz istasyonu frekans hatası sınırı: geniş alan ±0,05 ppm; orta menzil ve yerel alan ±0,1 ppm, 1 ms üzerinde ([104] Tablo 6.5.1.2-1). 3,5 GHz'de ±0,1 ppm = ±350 Hz, ±2 ppm = ±7 kHz (hesap).
- Aile veri sayfasındaki ±2,0 ppm bu sınırı karşılamaz; standart uyumu için REF girişine 10 MHz disiplinli kaynak (GPSDO/OCXO) gerekir. srsRAN belgesi de harici saati zorunlu tutmaz, telefon hücreyi göremiyor veya bağlanamıyorsa önerir ([SRS-COTS]).
- FPGA, REF işaretini kendisi 10 MHz veya PPS olarak ayırt eder ve 40 MHz VCTCXO'yu buna kilitler; ayar aralığı ±5 ppm ([UHD-SRC] `b205_ref_pll.v`).
- `clock_source=external` ile `time_source=external` birlikte verilemez; UHD hata verir ([UHD-SRC] `update_clock_source`). Karar: harici kaynak varsa `clock_source=external` + 10 MHz, `time_source=internal`. Tek hücrede mutlak zaman gerekmez. Komşu TDD hücreyle örtüşme olursa 3 µs faz eşlemesi gerekir ([133] 7.4.2); bu durumda PPS seçilir.
- `ref_locked`'ı `radio-evt` okur: hücre açılmadan önce bir kez, sonra 1 s aralıkla. `clock_source=external` iken açılışta kilit yoksa hücre açılmaz; çalışırken kilit düşerse `ref_unlocked` olayı üretilir, `warn` kaydı yazılır ve yayın sürer.

---

## 2. Gerçek zaman tasarımı

Bu bölümdeki CPU numaraları, frekanslar, ölçümler ve sistem ayarları birinci hedef olan i7-1355U dizüstüne aittir. İkinci hedefin (Jetson Orin NX 16 GB) karşılıkları `orin-nx.md`'dedir. Thread adları, öncelik sırası, 2.5'teki veri yolu, 2.6'daki slot kuralları ve 2.7'deki kabul sınırları iki makinede ortaktır.

### 2.1 Makine

| | P çekirdek | E çekirdek | Kaynak |
|---|---|---|---|
| CPU numaraları | 0-1 (çekirdek 0), 2-3 (çekirdek 1) | 4–11 | ölçüm A.1 |
| L1d / L2 | 48 KB / 1,25 MB çekirdek başına | 32 KB / 2 MB, dörtlü kümede ortak (4–7, 8–11) | ölçüm A.1 |
| L3 | 12 MB, tümü ortak | | ölçüm A.1 |
| Azami frekans | 5,0 GHz | 3,7 GHz | ölçüm A.1 |
| **Sabit frekans** | **2,1 GHz** | **1,5 GHz** | karar, 2.2 |

- Tüm CPU'larda CPUID yaprak 7'nin EBX/ECX/EDX ve alt yaprak 1 EAX değerleri aynıdır (ölçüm A.2): thread'ler çekirdek türleri arasında komut seti açısından serbestçe taşınabilir.
- HT kardeşi doluyken P çekirdeğinde 14×1536 noktalı FFT 16,2 µs'den 31,2 µs'ye çıkar (ölçüm A.5): kardeş CPU'nun kattığı iş gücü bu yükte sıfırdır. **Karar:** CPU 1 ve 3 yalıtılır ve boş bırakılır.
- E kümesinde dört çekirdek de doluyken aynı FFT 40,0 µs'den 63,2 µs'ye çıkar (ölçüm A.5). LDPC çözücüsünün komşu yükten etkilenmesi 2.4'tedir.

### 2.2 Güç, ısı, frekans

- Paket uzun dönem güç sınırı 17 W, kısa dönem 55 W (`intel-rapl-mmio`, ölçüm A.1).
- 12 CPU AVX2/FMA yükünde: ilk 5 s'de P 3,2 GHz, 98 °C; 10 s'den sonra P 2,1 GHz, E ≈ 1,5 GHz, ≈ 79 °C'de sabit (ölçüm A.6). Yalnız CPU 0, 2, 5, 6 yüklüyken P 2,4–3,0 GHz, E 1,85–2,2 GHz.
- **Karar:** 12 CPU'nun tümünde `scaling_min_freq = scaling_max_freq`: **P 2100 MHz, E 1500 MHz**. Bunlar, tüm CPU'lar AVX2 ile doluyken 17 W'ta sürdürülen değerlerdir; hücrenin yükü bundan azdır. CPU 8–9 da sınırlanır, çünkü masaüstünün turbo'ya çıkması ortak güç bütçesini RT çekirdeklerden alır.
- Bu belgede ve `phy.md` 5'te tüm süre bütçeleri bu frekansta geçerlidir. Çevrim olarak ölçülen süreler çevrim / frekans ile hesaplanır; masaüstü turbo süreleri kapasite hesabına girmez.
- Değerler `configs/host/`'tadır. Yükseltme koşulu: 30 dakika 40 MHz tam yükte gerçekleşen frekans istenene eşit kalır ve `package_throttle_count` artmaz.
- İzleme: `metrics` thread'i 1 s aralıkla `x86_pkg_temp`, `scaling_cur_freq` ve `package_throttle_count` okur. Artış uzun süreli testte başarısızlıktır (Bölüm 7).

### 2.3 Uyanma gecikmesi

- C-state çıkış gecikmeleri: C1 1 µs, C2 127 µs, C3 1048 µs (ölçüm A.1). C3 çıkışı iki slottan uzundur.
- Ölçüm (500 µs periyot, `SCHED_FIFO` 90, µs). **Tümü yalıtımsız sistemdedir:** `isolcpus`/`nohz_full` yok, kesmeler dağınık, masaüstü açık, frekans serbest.

| Koşul | CPU | p50 | p99,9 | p99,99 | en çok | > 150 µs |
|---|---|---|---|---|---|---|
| Boş sistem, C-state açık, 60 s | 0 / 2 | 5,9 / 5,0 | 106 / 116 | 141 / 528 | 448 / 1251 | — |
| | 5 / 9 | 15,9 / 10,6 | 132 / 130 | 180 / 168 | 1308 / 1149 | — |
| Aynı CPU'da düşük öncelikli `pause` döngüsü (C-state yok), 60 s | 0 / 2 | 4,0 / 3,9 | 12 / 12 | 23 / 483 | 650 / 602 | — |
| | 5 / 9 | 4,6 / 4,8 | 10 / 9 | 18 / 17 | 22 / 34 | — |
| Aynı koşul, 580 s | 4 / 5 / 6 | 2,2 / 2,2 / 2,2 | 13 / 12 / 12 | 28 / 26 / 24 | 144 / 96 / 105 | 0 |
| | 7 (Wi-Fi kesmesi bu CPU'da) | 2,3 | 106 | 353 | 2895 | — |
| Aynı koşul, 420 s, ikinci koşu | 4 / 5 / 6 | 2,1 / 2,1 / 2,1 | 8 / 10 / 8 | 15 / 18 / 18 | 44 / 50 / 77 | 0 |
| | 10 / 11 | 2,2 / 2,1 | 12 / 11 | 16 / 16 | 47 / 44 | 0 |
| | 7 | 2,1 | 137 | 357 | 857 | 721 |
| Aynı koşul, 420 s, denetim koşusu | 4 / 5 / 6 | — | — | — | **3594** / 91 / 43 | 7 / 0 / 0 |
| | 0 / 2 | — | — | — | 540 / 653 | 15 / 162 |
| `cyclictest`, C-state açık, 60 s | 0 / 2 | 5 / 13 | 115 / 120 | 192 / 529 | 1546 / 1320 | 34 / 60 |
| | 4 / 5 / 6 | 3 / 2 / 2 | 93 / 67 / 63 | 192 / 187 / 167 | 1221 / 1452 / 1117 | 44 / 24 / 20 |
| | 7 | 2 | 203 | 716 | 12 120 | 242 |
| | 10 / 11 | 2 / 2 | 50 / 46 | 181 / 140 | 680 / 226 | 21 / 8 |
| 12 CPU AVX2 yükü, 60 s | 0 / 2 | 4,3 / 4,3 | 15 / 12 | 172 / 407 | 1241 / 638 | — |
| | 5 / 9 | 5,9 / 7,0 | 21 / 12 | 446 / 48 | 950 / 676 | — |

- C-state kapatılmadan 0,5 ms slot tutulamaz.
- C-state kapalıyken gövde (p99,99) E çekirdeklerde ≤ 28 µs'dir, ama yalıtımsız sistemde kuyruk **yinelenebilir değildir**: CPU 4 iki koşuda 44 ve 144 µs'de kalmış, üçüncüsünde 3594 µs görmüştür. Bu tablo CPU seçimini gerekçelendirir; hiçbir CPU'nun 150 µs ölçütünü geçtiğini **kanıtlamaz**. Kabul, yalnızca 2.8 ayarları uygulanmış sistemde yapılan ölçümle verilir (2.7).
- CPU 7'nin kuyruğu Wi-Fi kesmesiyle çakışır: `rtw88_pci` yalnızca bu CPU'ya düşüyordu (120 s'de 529 003 kesme, CPU 4'te 0; `/proc/interrupts` farkı). Kesmelerin RT CPU'lardan çıkarılması zorunludur.
- P çekirdeklerde aykırı değerler E'lerden sıktır; USB ve radyo thread'leri bu yüzden E çekirdeğe konur.
- **Karar:** CPU 0, 2, 4–7, 10, 11'de `pm_qos_resume_latency_us = 1` yazılır; yalnızca C1'e izin verir. 0 değeri "sınırsız" demektir ([ABI-PM]), yazılmaz. Boş CPU 1 ve 3 ile işletim sisteminin CPU 8–9'u derin uykuya girebilir.

### 2.4 Thread modeli

Bir CPU'da birden çok RT thread varsa yüksek öncelikli olan diğerini keser. Yerleşim makineye özgü `configs/host/<makine>.yaml` dosyasından gelir (4.9); kod CPU numarası, çekirdek türü veya makine adı içermez. Aşağıdaki plan i7-1355U'nundur; Orin NX'in planı `orin-nx.md`'dedir.

| CPU | Tür | Thread (öncelik) | İş |
|---|---|---|---|
| 0 | P | `l1-ul` (F70), `l1-worker/0` (F60) | PUSCH/PUCCH ön ucu; LDPC çözme |
| 1 | P-HT | — | Boş, yalıtılmış |
| 2 | P | `ran-slot` (F80), `l1-dl` (F80) | MAC + RLC; DL L1 |
| 3 | P-HT | — | Boş, yalıtılmış |
| 4 | E | xHCI kesmesi, UHD iç thread'leri `usb-evt` (F95), `radio-evt` (F94) | libusb olayları; diğer UHD çağrıları (1.3) |
| 5 | E | `radio-rx` (F90), `radio-tx` (F88) | UHD `recv`/`send`, biçim dönüştürme, slot tiki |
| 6 | E | `l1-rx` (F75), `l1-worker/1` (F60) | OFDM demodülasyon, PRACH; LDPC çözme |
| 7 | E | `l1-worker/2` (F60), `ran-up` (F50) | LDPC çözme; DRB PDCP, SDAP, GTP-U |
| 8 | E | UHD günlük thread'leri (F1) | Yalnızca UHD uyarısı üretilince |
| 9 | E | `core-upf` (F10) | Çekirdek ağ kullanıcı düzlemi |
| 8–9 | E | OTHER: `ran-cp`, `core-ctrl` (nice −10); `log`, `metrics`, `trace`; IMS sunucusu süreçleri; işletim sistemi, masaüstü, diğer tüm kesmeler | RRC, NGAP, ASN.1; çekirdek ağ kontrolü; diğerleri |
| 10 | E | `l1-worker/3` (F60) | LDPC çözme |
| 11 | E | `l1-worker/4` (F60) | LDPC çözme |

- F = `SCHED_FIFO`. Kritik DL işi CPU 2'dedir: `nohz_full` önyükleme CPU'sunu (CPU 0) kapsamaz ([KPARAM]).
- **LDPC işçileri 1P + 4E'dir** (`phy.md` 5.4). 1P + 2E, 40 MHz'te ağır yükte UL son teslim anını 421 µs aşar; CPU 10 ve 11 bu yüzden gerekir.
- **CPU 2'ye kod bloğu verilmez** (`phy.md` 5.4, kural 1). Başlamış blok başka işçiye taşınamaz ve CPU 2'de her tikte kesilir; en kötü durumda bir slotun çözmesi 2855 µs'ye uzar. CPU 2'nin güvenli boşluğu 50 µs'dir ve kazanç vermez.
- **`ran-slot` ve `l1-dl` eşit önceliktedir (F80).** Eşit öncelikli `SCHED_FIFO` thread'leri birbirini kesmez, sıraya girer (`sched(7)`). Böylece başlamış DL slotu tikle kesilmez. L1'in yayın kesimine kalan en küçük payı (hesap, `phy.md` 6.4; 40 MHz, 8 ardışık tikte MAC 300 µs): F80/F79 düzeninde kesim 620 µs, eşit öncelikte sıra bırakmadan 340 µs aşılır; eşit öncelik ve sıra bırakmayla 10 µs pay kalır. Bu, 4.9'daki "aynı CPU'da eşit öncelik yok" kuralının tanımlı istisnasıdır ve iki ek koşulu vardır:
  - `ran-slot` her tikten sonra `sched_yield()` ile sırayı bırakır; bekleyen `l1-dl` sonraki tikten önce çalışır.
  - İkisinin `Notifier`'ında yoklama kapalıdır (`spin_us = 0`): yoklayan thread eşitine CPU bırakmaz.
- **UHD iç thread'leri.** UHD, libusb olay thread'ini ve eşzamansız mesaj thread'ini `make` içinde, günlük thread'lerini (`uhd_log`, hızlı yol tüketicisi) ise ilk günlük çağrısında kendisi oluşturur; öncelik veya CPU atamaz ([UHD-SRC] `tasks.cpp`, `libusb1_base.cpp`, `log.cpp` `log_resource`). Hepsi, o anda çalışan thread'in politika ve maskesini devralır. **Kural**, bu sırayla:
  1. `register_converter` (1.2). Günlük yazmaz, thread açmaz.
  2. Süreç açılışında F1 ve CPU 8'e ayarlanmış geçici bir thread `uhd::log::set_console_level(warning)` çağırır; günlük thread'leri bu ayarla doğar.
  3. `uhd::usrp::multi_usrp::make`, F95 ve CPU 4'e ayarlanmış başka bir geçici thread'de çağrılır.

  Aygıtsız denemede 2. adım olmadan iki günlük thread'i de F95/CPU 4'te, 2. adımla F1/CPU 8'de oluştu (ölçüm A.8). F1, günlük kuyruğunun kilidini tutan thread'in CPU 8'deki normal süreçlerce kesilmesini önler.
- **Kilit paylaşımı.** UHD ve libusb kilitlerini yalnızca F90, F88, F94 ve F95 thread'leri kullanır (1.3). `radio-tx` kilit tutarken `radio-rx` onu keserse `usb-evt` en çok bir paketin dönüşümü kadar bekler (< 2 µs, hesap: 13,8 / 9). F95 ile normal öncelikli thread arasında ortak kilit yoktur.
- Devralma her `std::thread` için geçerlidir. **Kural:** thread'ler yalnızca `rt::Thread` ile oluşturulur (4.9).
- `core-upf` F10'dur: masaüstü yükü kullanıcı düzlemini geciktirmez.
- Bekleme biçimi (karar): önce en çok 5 µs `cpu_relax()` döngüsü (5.1), sonra futex (`Notifier`, 4.2). İki istisna: eşit öncelikli çift yoklamaz (yukarıda); LDPC işçisi, havuzda başlamamış iş varken uyumaz (`phy.md` 5.4). Ölçülen futex uyandırma gecikmesi: p50 1,6–2,6 µs, p99,9 28–37 µs; atomik değişkenle tek yön gecikme 19–41 ns (ölçüm A.4).

**RT doluluk sınırı.** `sched_rt_runtime_us` = 950000 (ölçüm A.1) değiştirilmez: bir CPU'nun RT thread'leri 1 s'lik dönemin %95'ini aşarsa çekirdek onları durdurur ([RTGRP]). Bu yüzden sonsuz döngüyle bekleme yasaktır. Karar, CPU başına iki sınır:

| Sınır | Pencere | Değer |
|---|---|---|
| Ortalama doluluk: o CPU'daki tüm F thread'lerinin toplamı, işçi dahil | 100 ms kayan (20 TDD periyodu) | ≤ %70 |
| Slot içi: `l1-dl` bitişi | slot başına | ≤ T(n) − 270 µs (yayın kesimi + `radio-tx` uyanması, 2.6) |

Doluluk (hesap; 40 MHz, 5 ms TDD periyodu ortalaması, sabit frekans, iki UL slotunda da 4. iletim, 256QAM, tüm PRB'ler). İşçi payı ≤ %29'dur, yoklama dahil, ağır yükte (`phy.md` 5.4):

| CPU | Bileşenler | Toplam |
|---|---|---|
| 0 | `l1-ul` 2 UL slotu · 177 µs (n = 4: 40 + 80 + RM_i 27 + 30) + S slotu PUCCH 40 µs = %8; işçi ≤ %29. İlk iletimde RM_i 60 µs'dir: 210 µs, %9, işçi payı daha küçük | ≤ %37 |
| 2 | `ran-slot` 10 · 100 µs + `l1-dl` 8 · 200 µs | %52 |
| 4 | USB kesmesi ve olayları (hedef) | ≤ %30 |
| 5 | Dönüştürme 26 µs/slot; 18 paket/slot · ≤ 5 µs `recv`/`send` (hedef) | ≤ %23 |
| 6 | OFDM 130 µs · 2,3 slot + PRACH 150 µs = %9; işçi ≤ %29 | ≤ %38 |
| 7 | İşçi ≤ %29; `ran-up` ≤ %30 (`ran-protocols.md` 11) | ≤ %59 |
| 10, 11 | İşçi ≤ %29 (komşu yük × 1,11 iken ≤ %32) | ≤ %32 |

- 20 MHz'te MAC dışındaki tüm bileşenler daha küçüktür; CPU 2 %36'dır (hesap: (10 · 100 + 8 · 100) / 5000).
- MAC her tikte en kötü süresinde (300 µs) çalışırsa CPU 2 = (10 · 300 + 8 · 200) / 5000 = %92'ye çıkar: ortalama sınır tutmaz. 300 µs, `ran-protocols.md` 11'de tek tek slotların en kötü değeridir; ortalaması ≤ 100 µs'dir. 100 ms penceresi bu ayrımı yapar.
- Tek slotta `ran-slot` 300 + uyanma 20 + `l1-dl` 200 = 520 µs, slot süresini aşar. Bu sınır ihlali değildir: sonraki tik en çok 220 µs sıra bekler, `l1-dl` bitişi sınırın içinde kalır (2.6).

**Aynı L2'yi paylaşan komşular.** CPU 4–7 bir L2'yi, CPU 8–11 başka bir L2'yi paylaşır. Komşu yük LDPC işçilerini yavaşlatır; `WorkerPool` her işçinin ölçülen hızıyla atama yaptığından iş yavaşlamayan işçilere kayar (`phy.md` 5.4). 8 yinelemede çevrim çarpanı; 40 MHz ağır yükteki UL payı, `phy.md` 5.4 tablolarının son sütunda adı geçen satırındadır:

| Komşu yük | Yavaşlayan | Çarpan | UL payı (`phy.md` 5.4) |
|---|---|---|---|
| Boş; ya da CPU 9'da hücre tepe hızında UDP + NAT (A.9) | — | 1,00 | "4. iletim, ağır", uyanma 37 µs |
| CPU 8 ve 9'da derleme (A.9) | CPU 10–11 | 1,11 | "CPU 10–11 × 1,11" |
| | CPU 10–11 | 1,20 | "CPU 10–11 × 1,20" |
| CPU 4 ve 9'da sürekli LDPC (`phy.md` 5.3) | Dört E işçisi | 1,21–1,24 | "E × 1,24", uyanma 37 µs |
| CPU 4–5'te yapay USB + radyo yükü, 40 MHz hızı (A.13) | CPU 6–7 | ≤ 1,04 | hesaplanmadı |
| Aynısı, iki kat hız (A.13) | CPU 6–7 | ≤ 1,11 | hesaplanmadı |

- CPU 6–7, USB ve radyo thread'leriyle (CPU 4–5) aynı L2'dedir. Gerçek USB yükünün etkisi ölçülmedi: A.13 aygıtın DMA yazmalarını içermez. Test planı 7.5'tedir.
- Bu CPU'da önbellek bölüştürme (RDT/CAT) yoktur (CPUID yaprak 7 EBX bit 15 = 0, ölçüm A.2); paylaşım donanımla sınırlanamaz.
- **Karar:** 40 MHz kabul testlerinde CPU 8–9'da derleme ve kıyaslama yapılmaz. `ldpc_cycle_ratio{cpu}` 1,2'yi aşarsa `warn` yazılır: dört E işçisi birden bu değerdeyken ortak plan 40 MHz ağır yükte sınırı 7 yinelemeye indirir (`phy.md` 5.4).

**CPU 8–9 yeterli mi?** Kapasite 2 · %100, 1,5 GHz'te:

| Yük | Pay | Dayanak |
|---|---|---|
| İşletim sistemi + masaüstü, geliştirme işi yokken | %53–115 | ölçüm A.10: serbest frekansta bir CPU'nun %24,6'sı (süreç toplamı) – %41'i (`/proc/stat`); hesap: · 2,17–2,80 (1,5 GHz E karşılığı, ölçülen meşgul çevrimden) |
| `core-upf`, hücre tepe hızı (17 768 paket/s; DL 154 + UL 45 Mb/s) | ≈ %20 (%17–24) | ölçüm: `core_upf_bench`, 14 400–20 300 çevrim/paket; hesap |
| NAT ve yönlendirme, aynı hız | %19 | ölçüm A.10: 3,7 GHz'te %7,5; hesap |
| `ran-cp`, `core-ctrl`, IMS sunucusu, günlük, metrik | %5 | varsayım; ölçülmedi, paket yolunda değiller |
| **Toplam** | **%97–159 / %200** | |

- **Sonuç: taşır, koşullu.** Kalan %41–103'tür (hesap). `core-upf` F10 olduğundan masaüstünden etkilenmez; sıkışmada masaüstü yavaşlar.
- `core-upf` 0,95 s'den uzun doyarsa çekirdek onu saniyede bir 50 ms durdurur: 4 s'lik DL selinde ses gecikmesi p99 ≤ 1,5 ms, en çok 48 ms (ölçüm, `core_upf_bench`).
- Derleme ve geliştirme araçları çalışırken taşımaz: o anda ölçülen işletim sistemi + masaüstü yükü %219–283'tür (ölçüm A.10). 40 MHz ve dayanıklılık testlerinde (7.2) grafik oturum ve geliştirme araçları kapalıdır.
- Ağ sürücüsünün paket maliyeti toplamda yoktur (Bölüm 10).

### 2.5 Kilitsiz veri yolu

- `radio-rx → L1`: 20 slotluk `cs16` halkası (`rx_samples`, 3.5). `radio-rx` doğrudan halkaya `recv()` eder. UL sembolü içeren slotlarda her paketten sonra `rx_chunk` halkasına bir eleman yazar; DL slotlarında `l1-rx` uyandırılmaz.
- `radio-rx → ran-slot`: `ind_slot` halkası, slot tiki (`phy.md` 6.1). Tikin tek üreticisi `radio-rx`'tir.
- `L1 → radio-tx`: 20 slotluk `tx_samples` halkası ve `tx_slot` (`phy.md` 6.5).
- L1 ↔ L2: `phy.md` 6.1'deki SPSC halkalar, `BufferRef` ile kopyasız.
- LDPC: `WorkerPool`, işçi başına ayrı kuyruk; ölçülen hızla en erken bitirene atama, boşalan işçi diğerlerinden çalar (4.3, `phy.md` 5.4). Tamamlanma, işçi başına bir SPSC halkasıyla `l1-ul`'a döner. Bloklayan `join` RT yolunda yoktur.
- Uyandırma: tüketici thread başına bir `Notifier` (4.2); bir thread birden çok halkayı aynı `Notifier` ile bekler.

**Zaman ekseni.** Hücrenin tek zaman birimi `SampleTime`'dır (4.10); `fs` örnek sayacıdır.

| Büyüklük | Tanım (N = slot örnek sayısı: 23 040 / 11 520) |
|---|---|
| 0 | SFN 0, slot 0'ın ilk DL örneği |
| s numaralı slotun DL başlangıcı | s·N |
| s numaralı slotun UL penceresi | [s·N − N_TA, (s+1)·N − N_TA), N_TA = 600 / 300 örnek (N_TA,offset = 25600·Tc = 13,02 µs, [133] Tablo 7.1.2-2; hesap) |
| `SlotPoint` | slot = s mod 20, sfn = ⌊s / 20⌋ mod 1024, hsfn = ⌊s / 20 480⌋ mod 1024 |
| Aygıt zamanı, TX | t0 + t / fs; t0 `start` anında seçilen tam slot sınırı |
| Aygıt zamanı, RX | t0 + (t + `tx_rx_offset_samples`) / fs. İstenen `START` anı bundan k0 tik öncedir (1.3) |

- `start(first_rx)`: `first_rx` = −N_TA. RX paketleri UL penceresine hizalı gelir; s slotunun son paketi (s+1)·N − N_TA'da biter ve tik, slot sınırından 13 µs önce tamamlanan veriyi bekler. Bu 13 µs, 2.6'daki `d` hesabına katılmaz.
- Zaman çevirisi tam sayı aritmetiğidir: MCR/fs 1 veya 2'dir, aygıt tik sayısı = örnek · oran.
- `SlotClock` (4.10) konak saatini bu eksene bağlar; `sample_now()` ve `mono_at()` USB'ye gitmez.

### 2.6 Slot zaman çizelgesi

Başvuru: T(n) = slot n'nin havadaki başlangıcı. `dl_lead_slots = 2` (`phy.md` 6.2 ile aynı alan). Tik k, T(k) + d'de `ran-slot`'ta çalışmaya başlar ve slot k + 3'ü çizelgeler.

**d bütçesi** (slot sonundan `ran-slot`'un ve `l1-rx`'in veriyi görmesine; 20 ve 40 MHz'te aynı, paket boyları eşit):

| Adım | Süre | Dayanak |
|---|---|---|
| Son paketin USB'den geçişi, TX paketiyle sıra beklemesi dahil | 39 µs | hesap: 2 · 7696 B / 400 MB/s |
| xHCI kesme birleştirmesi | 40 µs | `imod_interval = 40000` ns, modül parametresi yok ([LNX-XHCI]). Dizüstüne özgüdür; Orin NX'te bu adım yoktur (`orin-nx.md` 1.7) |
| Kesme → `usb-evt` uyanması | 20 µs | hedef |
| `usb-evt` → `radio-rx` uyanması | 20 µs | hedef |
| Son paketin dönüştürülmesi ve halkaya yazma | 5 µs | hesap: 13,8/9 + UHD çağrısı |
| `radio-rx` → `ran-slot` / `l1-rx` uyanması | 20 µs | hedef |
| **Toplam** | **144 µs → d ≤ 150 µs** | |

- Paket hizası (1.2) olmasaydı son pakette bir paket süresine kadar (59–88,5 µs) bekleme eklenirdi.
- Son üç uyanmanın zinciri ölçüldü (yalıtımsız, C-state'siz, 60 s, `usb-evt` benzetimi CPU 4'te zamanlayıcıyla; ölçüm A.11), kaynak uyanmasından itibaren µs:

| Varış | p50 | p99,9 | p99,99 | en çok |
|---|---|---|---|---|
| `radio-rx` | 3 | 8 | 16 | 34 |
| `l1-rx` | 7 | 14 | 30 | 59 |
| `ran-slot` | 5 | 12 | 218 | 653 |

  CPU 2'nin kuyruğu P çekirdeğin yalıtımsız davranışıdır (2.3). Ölçüm serbest frekanstadır; sabit frekanstaki değeri ölçülmedi.

**DL yolu** (40 MHz, sabit frekans, hedef; T(n)'ye göre):

| Adım | Süre | Bitiş | `ran-slot` en kötü (300 µs) |
|---|---|---|---|
| Tik: `ran-slot` çalışmaya başlar | d ≤ 150 | −1350 | −1350 |
| `ran-slot`: MAC + RLC (`ran-protocols.md` 11) | 100 ortalama | −1250 | −1050 |
| `l1-dl` uyanması + DL L1 (`phy.md` 5.1) | 20 + 200 | −1030 | −830 |
| `radio-tx` uyanması + dönüştürme + `send()` | 20 + 60 | −950 | −750 |
| İlk paketin FPGA'ya varışı | 100 | **−850** | **−650** |

```
           T(n-3)    T(n-2)    T(n-1)    T(n)
hava      |-- n-3 ----- n-2 ----- n-1 ----- n --
radio-rx  |dd
ran-slot  |   MM
l1-dl     |     DDDD
radio-tx  |          X
FPGA      |           uu... pay 850 us ..YYYY
son an    |                    L    K
```

(Bir karakter 50 µs; d tik gecikmesi, M MAC, D DL L1, X dönüştürme + `send()`, u FPGA'ya varış, Y yayın, L MAC mesajının L1'e son geliş anı, K yayın kesim noktası.)

- **L1'e teslim sınırı:** MAC mesajı en geç T(n) − (270 + B) µs'de varmalıdır (`phy.md` 6.4; hesap: kesim 250 + `radio-tx` uyanması 20 + B). B, L1'in bildirdiği `dl_budget_us()`'tur: mesajdan `tx_slot`'a kadar, uyanma dahil (`phy.md` 6.5). `dl_lead_slots`'a bağlı değildir.

| L1 arka ucu | 40 MHz: B / son an | 20 MHz: B / son an |
|---|---|---|
| `CpuL1` | 220 / **T(n) − 490 µs** | 120 / T(n) − 390 µs |
| `CudaL1` | 220 / T(n) − 490 µs | 220 / T(n) − 490 µs |
| `CudaL1`, yedek kip (LDPC parçalı, `orin-nx.md` 4.6) | 280 / T(n) − 550 µs | 280 / T(n) − 550 µs |

  Bu andan önce gelen her mesaj işlenir; **verinin yayımlanması ayrıca L1'in kesime yetişmesine bağlıdır.** Yetişmezse slot kaçar ve L2'ye `SlotMissed` bildirilir (aşağıda).

L1'in kesime (−270) kalan en küçük payı; 40 MHz, eşit öncelik ve sıra bırakma (2.4), DL L1 uyanmasıyla 220 µs (hesap; tablonun kaynağı `phy.md` 6.4):

| Durum | Pay |
|---|---|
| Olağan (mesaj −1250, L1 bitişi −1030) | 760 µs |
| Tek tikte MAC 300 µs; d 0–150 µs, bir tik ve bir `l1-dl` uyanmasında 150 µs | 210 µs |
| Aynı koşul, iki ardışık tikte MAC 300 µs | 60 µs |
| Aynı koşul, 8 ardışık tikte MAC 300 µs | 10 µs; sonraki her tik 20 µs düşürür, 9. tikte 10 µs aşılır |
| `ran-slot` 653 µs geç uyanır (yalıtımsız ölçümün en büyüğü, yukarıda), MAC 100 µs | 107 µs |
| Aynısı, o tikte MAC 300 µs | 93 µs aşılır |
| Her uyanma 150 µs ve her tikte MAC 300 µs | 50 µs aşılır |

- Slot verisi bu tabloda payı pozitif olan her durumda yayımlanır. Aşılan durumlarda sıfır slotu gider, L2 DL TB'lerini yeniden gönderir; zincir durmaz.
- MAC'in 300 µs'yi art arda 8 tikten uzun sürdürmesi `ran-protocols.md` 11 hedefinin (ortalama ≤ 100 µs) ihlalidir. Aşılan her slot `dl_slot_missed`'i artırır; ölçüt 0'dır (2.7).
- Sınırdan sonra gelen mesajda slot L1'in kendi durumundan yayınlanır (SSB, TRS), `LateRequest` yazılır ve `sched_late` artar.
- Hava arayüzü gecikmesini azaltmak için `dl_lead_slots = 1` denenir (sınır −490 iken): mesaj −750'de, `ran-slot` en kötüsünde −550'de gelir; sınıra pay 260 / 60 µs'dir (hesap). Geçiş koşulu: 24 saatlik testte `dl_slot_missed`, `slot_lost_tx` ve `sched_late` 0. **`CudaL1`'in yedek kipinde yasaktır:** sınır −550'dir, MAC 300 µs iken pay 0 kalır (`phy.md` 6.4).
- **Yayın kesim noktası:** `radio-tx`, T(n) − 250 µs'ye (`tx_cutoff_us`) kadar slot tamponunu almazsa önceden hazır sıfır slotunu gönderir, `dl_slot_missed` sayar ve `ind_tx` ile `SlotMissed` bildirir (3.5); yayın akışı durmaz. Kesimden sonraki adımlar 180 µs sürer (hesap: 20 + 60 + 100), 70 µs pay kalır. L1 planlanan −1030'dan 760 µs gecikebilir (−270).
- **Saat hatası kesimin 70 µs payından düşer.** Kesim anı `SlotClock`'tan okunur. Saat bir paketi, havadaki bitişinden D_rx sonra görür (D_rx: havadan `observe`'a en kısa süre) ve bunu `delivery_delay_ns` kadar düzeltir (4.10). Kalan e = D_rx − `delivery_delay_ns` kadar kesim geç olur, pay 70 − e µs'dir. D_rx = 27–47 µs (hesap: USB 19,2 + `usb-evt` uyanması 0–20 + `radio-rx` uyanması 3 + dönüştürme 5; kesme birleştirmesi katılmaz: TX'in sustuğu bölümde RX paketleri 55,6 / 83,3 µs arayla gelir, 40 µs'lik aralık dolmuştur ve süzgeç en kısa gecikmeyi seçer):

| `delivery_delay_ns` | e | Pay |
|---|---|---|
| 0: düzeltme yok | 27–47 µs | 23–43 µs |
| 27 000: varsayılan | 0–20 µs | 50–70 µs |
| Ölçülmüş | 4.10'daki bölüştürme hatası | 70 µs − e |


**Tik üretimi.** Tik k'yı yalnızca `radio-rx` üretir ve `ind_slot`'a yazar (`phy.md` 6.1); çizelgeleme sıkı sırayladır, slot atlanmaz.

| Durum | Davranış |
|---|---|
| Olağan | Slot k − 1'in son örneğini içeren paket alınınca |
| Veri gecikti | T(k) + 250 µs'de `recv()` zaman aşımına uğrar; tik `SlotClock`'tan üretilir, eksik örnekler gelince işlenir; 9 slottan eskisi kayıp bildirilir (3.5) |
| RX taşması | `recv()` UHD içinde ≥ 1 ms bloklanır (1.3). Bu sürede tik gecikir: kaçan tikler dönüşte sırayla yazılır, zamanı geçmiş slotlar için L1 `LateRequest` üretir. Ardından akış yeniden hizalanırken tikler `SlotClock`'tan sürer |
| `radio-rx` 6 slottan uzun geciktiyse | Kaçan tikler topluca yazılmaz, "Yeniden başlatma" durumuna geçilir (1.3); tikler gecikmeyle sürer (3.5). `ind_slot` derinliği 8 olduğundan taşmaz |

- Taşma, kuyruktaki 64 paketin (3,56 / 5,33 ms) tükenmesi demektir; UHD'nin 1 ms'lik boşaltması bu gecikmeye eklenir. Bu sırada `l1-dl` kesim anına kadar mesaj almazsa slotu kendi durumundan üretir (SSB, TRS); yayın durmaz.
- Boşluğa düşen UL slotları `lost_samples > 0` ile işaretlenir; L1 bunları `NotProcessed` bildirir.

**UL yolu.** PUSCH'un tek süre sınırı, sonucun kullanılacağı tiktir: `UlTtiRequest.pusch_due` = u + 5 (`phy.md` 5.4). Slot 8 → tik 13, slot 9 → tik 14. Değerler `phy.md` 5.4'tendir. L1 yapay bir üst sınır uygulamaz; çözme sonraki slotlara taşar, iki UL slotunun çözmesi üst üste biner.

| Olay (örnek varışından) | Süre | Son an |
|---|---|---|
| Sembol sembol OFDM demodülasyon | akış sırasında; son sembol + ≤ 10 µs | — |
| PUCCH (4–32 kaynak) | 87–367 µs | hedef tik u + 2, kesin sınır tik u + 3 (≥ 850 µs) |
| PUSCH üzerindeki UCI (4–32 UE) | 167–447 µs; her uyanma 150 µs iken ≤ 560 µs | hedef tik u + 2, kesin sınır tik u + 3 (≥ 850 µs) |
| PRACH | 197 µs; uyanma 150 µs iken 310 µs | tik u + 2 (≥ 350 µs) |
| PUSCH CRC sonucu | aşağıda | tik u + 5: 2000 − d ≥ 1850 µs |

40 MHz, art arda iki UL slotu, ikisinde de 4. iletim (46 satır, 14 CB, 8 yineleme), 32 UCI, uyanma 37 µs (`phy.md` 5.4 "ağır" satırı); CPU 2'de her tikte MAC 300 µs. Bir karakter 50 µs:

```
             T(8)      T(9)      T(10)     T(11)     T(12)     T(13)     T(14)     T(15)
hava        |UUU s8 UUUUUU s9 UUU-- s10 ----- s11 ----- s12 ----- s13 ----- s14 ---
l1-rx    (6)|  oooooooooooooooooooooPPP
l1-ul    (0)|              888888888 999999999        b           b
LDPC slot 8 |                       888888888888888888
LDPC slot 9 |                                 99999999999999999999
CPU 2       |   MMMMMMDDDDMMMMMMDDDDMMMMMMDDDDMMMMMMDDDDMMMMMMDDDDMMMMMMDDDD
sonuç       |                                          8           9
pusch_due   |                                                  8         9
```

(o OFDM, P PRACH, 8/9 o slotun ön ucu veya LDPC'si, b TB bildirimi, M `ran-slot`, D `l1-dl`.)

- Sonuç süreleri ve paylar `phy.md` 5.4'tedir ("Sonuç: 8 tam yineleme sığar" ve "Dört E işçisi birden yavaşlarsa" tabloları). 40 MHz ağır yükte 8 yineleme sığar, komşu yük CPU 10–11'i yavaşlatınca slot 9'un sınırı 7'ye iner; 20 MHz'te o tabloların bütün yüklerinde sınır 8 kalır.
- **DL etkilenmez:** CPU 2'de LDPC işçisi yoktur, CPU 5'te de yoktur; `ran-slot`, L1 sonucunu beklemeden tikle çalışır.
- 7D1S2U'da 10 slotun 2'si UL'dir; iki UL slotunun çözme yükü sonraki slotlara yayılır. Slot başına 500 µs sınırı konmaz.
- Süreye sığmayan TB'de yineleme sınırı kendiliğinden iner (en az 4), sığmazsa `deadline_hit` ile yine zamanında bildirilir (`phy.md` 5.4, kural 4–5).

### 2.7 Çekirdek ayarları, PREEMPT_RT ve kabul ölçütü

Çalışan çekirdek: 6.8.0-149-generic, `PREEMPT_DYNAMIC`, `HZ=1000`, `NO_HZ_FULL` ve `RCU_NOCB_CPU` derlenmiş; önyükleme kipi `voluntary` (ölçüm A.1).

Ubuntu 22.04'te PREEMPT_RT:

| Paket | Çekirdek | Durum |
|---|---|---|
| `linux-realtime` (universe) | 5.15.0-1032 | Arşivde herkese açık; Canonical bunu "yalnızca örnek" diye tanımlar, güncellemeler Ubuntu Pro ister ([RT-BLOG]; `apt-cache policy`) |
| `ubuntu-realtime` / `linux-realtime-hwe-22.04` | 5.15 / 6.8 | Ubuntu Pro ile; HWE sürümü 6.8 tabanlı, yalnız `generic` varyant ([RT-PRO], [RT-REL]) |

- Pro kişisel kullanımda 5 makineye kadar ücretsizdir ([PRO]). Bu makine Pro'ya bağlı değildir (ölçüm A.1). Livepatch ile birlikte etkinleştirilemez ([RT-PRO]).
- **Karar:** başlangıç, mevcut 6.8 genel çekirdek + `preempt=full` + yalıtım. 5.15 RT seçilmez: kurulu HWE çekirdeğinden eskidir. RT gerekirse `linux-realtime-hwe-22.04`.

**Uyanma gecikmesi kabul ölçütü.** Koşul: 2.8 ayarları uygulanmış, sabit frekans, CPU 0, 2, 4–7, 10, 11'de aynı anda, 1 saat; CPU 8–9'da `stress-ng`, hücre tam yükte. Araç: `cyclictest` (500 µs, F90) ve `gstack-rt-probe` (4.9 planıyla, eşit öncelikli çift dahil). Yalıtımsız ölçüm (2.3) kabul sayılmaz. `gstack-rt-probe` 1 saat koşar; `--seconds` ile daha kısa koşu kabul değildir: sınırlar içindeyse 3, dışındaysa 1 ile çıkar.

| # | Ölçülen | Sınır | Sınırın dayanağı |
|---|---|---|---|
| 1 | Her CPU'da p99,9 | ≤ 37 µs | `phy.md` 5.4 modelinin varsayımı; 40 MHz ağır yükün oradaki payı buna dayanır |
| 2 | Her CPU'da en çok | ≤ 150 µs | Her uyanma 150 µs olsa 40 MHz ağır yükte pay neredeyse biter ve slot 9'un CB'leri süre sınırında kesilir (`phy.md` 5.4) |
| 3 | Tik gecikmesi: slot sonu → `ran-slot` başlangıcı, p99,99 / en çok | ≤ 150 / ≤ 400 µs | d; 400 µs'lik tek tikte L1'e teslim payı `ran-slot` en kötüsünde 310 µs kalır (hesap: 560 − 250) |
| 4 | `sched_late`, `dl_slot_missed`, `slot_lost_tx` | 0 | 2.6 |
| 5 | `ldpc_iter_capped` (yineleme sınırı 8'in altına indi), `deadline_hit` | 0 | `phy.md` 5.4, kural 4–5 |

| Sonuç | 20 MHz | 40 MHz |
|---|---|---|
| 1–5 tutuyor | Kabul | Kabul |
| 1 tutmuyor, 2–5 tutuyor | Kabul (her uyanma 150 µs iken de 8 yineleme payla sığar, `phy.md` 5.4) | Kabul edilmez: ağır yükün payı 37 µs varsayımına bağlıdır; uyanmalar uzadıkça pay neredeyse biter ve CB'ler süre sınırında kesilir (`phy.md` 5.4) |
| 2 veya 3 tutmuyor | Kabul edilmez; kaynak bulunur | Kabul edilmez; kaynak bulunur |

- Kaynak arama: `trace-cmd` ile `osnoise`/`timerlat` (çekirdekte derlenmiş). Kaynak çekirdeğin kesilemeyen bölümü ise RT çekirdeğe geçilir; aygıt kesmesi veya donanım (SMI) ise RT çekirdek çözmez, kaynak kaldırılır.
- RT çekirdekte kesme işleyicileri thread olur; `irq/<no>-xhci` thread'i F96 yapılır.

### 2.8 Sistem ayarları listesi

Uygulama `scripts/host/rt.sh` ile yapılır: `check <plan>`, `apply [--runtime] [--dry-run] <plan>`, `revert [--runtime] [--dry-run]`. Betik yalıtılacak CPU'ları ve frekansları `configs/host/<makine>.yaml`'dan okur; `check` root istemez ve sapmaları listeler. `--runtime` önyükleme girdisine dokunmaz. `--dry-run` hiçbir şey yazmadan, değişecek her dosyayı, değeri ve koşulacak her komutu sırasıyla listeler; root istemez. Önyükleme parametrelerinin yeri plandaki `boot` anahtarıyla seçilir: dizüstünde ayrı bir GRUB girdisi (normal önyükleme değişmez), Orin NX'te `extlinux.conf`. `check` yalnızca planda bulunan ayarları denetler; Orin çekirdeğinde olmayan `nohz_full` ve `rcu_nocbs` o planda yer almaz (`orin-nx.md` 2.6). Önyükleme sonrası ayarları `gstack-rt.service` uygular (Bölüm 9).

**Kurulum.** `gstack-rt.service` betiği root olarak çalıştırır; betiği, planı ya da üstlerindeki bir dizini yazabilen herkes root olur. Bu yüzden ikisi de root'a ait `/opt/gstack` altına kurulur ve oradan çalıştırılır. Kullanıcının bu ağaçta yazabildiği dizin yoktur; `CAP_NET_ADMIN` ile koşan Kamailio da root'a ait kurulur (`ims.md` 6.2). Deponun kökünde, betik veya plan her değiştiğinde yeniden:

```sh
sudo install -d -o root -g root -m 755 /opt/gstack /opt/gstack/scripts /opt/gstack/scripts/host \
  /opt/gstack/scripts/host/boot /opt/gstack/configs /opt/gstack/configs/host
sudo install -o root -g root -m 755 scripts/host/rt.sh /opt/gstack/scripts/host/
sudo install -o root -g root -m 644 scripts/host/boot/*.py scripts/host/boot/*.sh /opt/gstack/scripts/host/boot/
sudo install -o root -g root -m 644 configs/host/i7-1355u.yaml /opt/gstack/configs/host/
```

`rt.sh --runtime`, yani birimin kullandığı kip, kendi dosyalarından biri, plan ya da üst dizinlerinden biri root dışında birine aitse veya grup ya da diğerleri yazabiliyorsa hiçbir şey yapmadan durur.

| Ayar | Değer | Şu an | Kaynak |
|---|---|---|---|
| Önyükleme: `isolcpus=` | `managed_irq,domain,0-7,10-11` | yok | [KPARAM] |
| Önyükleme: `nohz_full=` | `1-7,10-11` | yok | [KPARAM] |
| Önyükleme: `rcu_nocbs=` | `0-7,10-11` | yok | [KPARAM] |
| Önyükleme: `irqaffinity=` | `8-9` | yok | [KPARAM] |
| Önyükleme: `preempt=` | `full` | `voluntary` | [KPARAM] |
| xHCI kesmesi `smp_affinity_list` | `4` | 8-11 | ölçüm A.1 |
| `irqbalance` | `--banirq=<xhci>`; yalıtılmış CPU'ları kendisi dışarıda bırakır | etkin | [IRQB] |
| `cpuN/power/pm_qos_resume_latency_us`, N = 0, 2, 4–7, 10, 11 | `1` | sınırsız | [ABI-PM] |
| `scaling_min_freq` = `scaling_max_freq`, N = 0–3 | 2 100 000 kHz | 5,0 GHz üst sınır | 2.2 |
| `scaling_min_freq` = `scaling_max_freq`, N = 4–11 | 1 500 000 kHz | 3,7 GHz üst sınır | 2.2 |
| `scaling_governor` | `performance` | `powersave` | [UHD-X3X0] "Setting the CPU Governors" |
| `RLIMIT_RTPRIO` / `LimitRTPRIO=` | 99 | 99 (`usrp` grubu) | [UHD-GEN] "Thread priority scheduling" |
| `RLIMIT_MEMLOCK` / `LimitMEMLOCK=` | ≥ 1 GB | ≈ 4 GB | — |
| `RLIMIT_NICE` / `LimitNICE=` | −10 | 0: negatif nice verilemez (ölçüm A.1) | systemd.exec(5) |
| `vm.nr_hugepages` (2 MB) | 128 | 0 | — |
| `kernel.sched_rt_runtime_us` | 950000 (dokunulmaz) | 950000 | [RTGRP] |
| `net.core.rmem_max` | ≥ 4 194 304 | 50 000 000 (`sysctl net.core.rmem_max`) | N3 alma tamponu, `ran-protocols.md` 7.3 |
| SDR ile aynı xHCI'deki diğer aygıtlar | Kamera, Bluetooth ve Logitech alıcısı hücre çalışırken kullanılmaz | Üçü de Bus 001'de; SDR'nin USB3 yolu Bus 002, denetleyici ve IRQ 125 ortak | ölçüm A.1 |
| `irq/<xhci>-…` thread'inin önceliği, yalnız `PREEMPT_RT` çekirdekte (`/sys/kernel/realtime` = 1) | F96 | — (thread yok) | 2.7 |
| Güç | Şebeke | şebeke | — |
| Güç kipi ve saat, yalnız Jetson (plandaki `power` anahtarı) | `nvpmodel -m <power.nvpmodel>`, ardından `jetson_clocks`; `check`, kipi ve GPU saatini (`power.gpu_mhz`) denetler | — (dizüstünde anahtar yok) | `orin-nx.md` 1.4 |

- Makinede tek xHCI denetleyicisi vardır (`lspci`, ölçüm A.1); SDR'yi başka denetleyiciye taşımak mümkün değildir. Diğer aygıtların kesmesi `usb-evt`'nin CPU'suna düşer.
- `isolcpus`, çekirdek belgesinde "deprecated" işaretlidir ve yerine cpuset önerilir ([KPARAM]). cpuset `isolated` bölümü seçilmedi: gNB süreci hem yalıtılmış hem serbest CPU'larda thread çalıştırır; cpuset ile bu, süreci thread kipli cgroup'lara bölmeyi ve her açılışta root yetkisini gerektirir.
- `domain` yalıtımı sayesinde masaüstü ve işletim sistemi süreçleri ek ayar olmadan yalnızca CPU 8–9'da koşar.
- Bellek: süreç açılışta tüm havuzları ayırır, `mlockall(MCL_CURRENT|MCL_FUTURE)` çağırır, RT yığınlarına önceden dokunur. Havuzlar `MAP_HUGETLB` ile alınır; alınamazsa `madvise(MADV_HUGEPAGE)` (`transparent_hugepage=madvise`, ölçüm A.1) ve `warn` kaydı.
- **Plan önce denetlenir:** `rt.sh`, planı `load_plan` ile aynı kurallarla okur (`scripts/host/boot/read_plan.py`; 4.9). Tek kural bozuksa hiçbir şey yazmadan durur. Betiğe yalnızca sayılar, sayılardan kurulan CPU listeleri ve sabit kümelerdeki sözcükler geçer: bunların bir kısmı root'un çalıştırdığı `/etc/grub.d` betiğine yazılır. İki okuyucunun aynı planları kabul ve ret ettiğini `thread_plan_test` sınar.
- **Geri alma:** `apply` her değeri değiştirmeden önce saklar. Hata veya sinyalle kesilirse yalnızca kendi değiştirdiklerini geri alır, önceki bir `apply`'ın ayarları kalır; öldürülürse `revert` ilk `apply`'dan önceki değerlere döner. Geri alma başladıktan sonra Ctrl-C, kapanan terminal ve kopan boru (`| tee`) onu durdurmaz. Çalışan çekirdeğin değerleri `/run/gstack-rt`'de (yeniden başlatmada ikisi birlikte sıfırlanır), kalıcı olanlar `/var/lib/gstack-rt`'de durur: önyükleme girdisinin varlığı ve ilk `apply`'dan önceki `nvpmodel` kipi. `nvpmodel` kipi yeniden başlatmada korunduğundan `revert` onu sonra da geri getirir; kip değişmezse elle yapılacak komutu yazar ve hata ile çıkar.
- **`grub.cfg` hiçbir anda boş ya da yarım değildir.** `update-grub`, `grub.cfg`'yi boşaltıp yeni metni içine kopyalar (`grub-mkconfig` 2.06, `cat ${grub_cfg}.new > ${grub_cfg}`); orada kesilirse makine açılmaz. `rt.sh` onu çalıştırmaz: `grub-mkconfig -o` ile aynı dizinde `grub.cfg.gstack-rt` üretir, denetler ve `rename` ile yerine koyar; sahip ve izinler aynı kalır. Denetim: `/etc/grub.d`'deki çalıştırılabilir her betiğin `### BEGIN`/`### END` çifti var, kurulu sistemin girdisi ve adı geçen çekirdek ile initrd dosyaları var, `gStack RT` girdisi beklendiği gibi var ya da yok, `grub-script-check` geçiyor. Üretim sırasında INT, TERM, HUP, QUIT ve PIPE işi kesmez.
- **Elektrik kesintisi:** GRUB, ext4'ün günlüğünü işletmeden okur ([GRUB-EXT2]); `fsync` ve `rename` tek başına yetmez. Yeni dosya, adını almadan önce `syncfs` ile yerine yazılır (`syncfs`, günlük kaydından sonra blok aygıtını da yazar, [LNX-SYNC]); eski dosya, dizin diske yazılana kadar ikinci bir adla (`grub.cfg.gstack-rt-old`) tutulur. Böylece GRUB her durumda ya eski ya yeni dosyanın tamamını bulur. Bu makinede `/boot` kök ext4 bölümündedir (`findmnt`), EFI bölümündeki `grub.cfg` yalnızca buradakini çağırır (`strings /usr/sbin/grub-install`: `configfile $prefix/grub.cfg`).
- **Aynı anda başka yazan:** apt, dpkg veya başka bir `update-grub` çalışıyorsa `apply` hiçbir şey değiştirmeden, `revert` ise menüye dokunmadan durur ve bunu yazar. Üretim boyunca dpkg kilitleri `rt.sh`'tedir. Bu sırada elle başlatılan `update-grub` beklenir ve menü yeniden denetlenir; bozulmuşsa yeniden üretilir.
- **`revert`** girdi kaydı (`/var/lib/gstack-rt/boot`) varsa `/etc/grub.d/99_gstack_rt`'yi siler ve menüyü her durumda yeniden üretir; kayıt ancak sonuç denetlenince silinir. Üretilemezse `grub.cfg` olduğu gibi kalır, bu yazılır ve `revert` yeniden koşulur. Eski bir kopya hiçbir zaman geri konmaz, çünkü araya giren çekirdek güncellemesi o kopyadaki çekirdekleri silmiş olabilir ve makine açılmaz. `99_gstack_rt` hiçbir durumda hata ile bitmez: kopyalanacak girdi yoksa uyarır ve girdi yazmaz, böylece çekirdek güncellemesinin `update-grub`'ını durdurmaz.
- **RT girdisiyle açılış:** bu makinede menü gizlidir (`/boot/grub/grub.cfg`: `timeout_style=hidden`, `timeout=0`). Tek seferlik seçim `sudo grub-reboot gstack-rt` ve yeniden başlatmadır. GRUB seçimi (`next_entry`) açılırken siler; ondan sonraki açılış yine normal girdidir.
- `check`, aynı xHCI'deki diğer aygıtlara bakmaz: kamera ve Bluetooth yerleşiktir, hep görünür; kullanılıp kullanılmadıkları sysfs'ten güvenilir okunamaz. Bu satır işletme kuralıdır.
- Süreç açılışta `check` ile aynı denetimleri yapar; `realtime: strict` yapılandırmasında eksik ayar başlatmayı durdurur, `realtime: relaxed` kaydeder, `realtime: off` denetim yapmaz (4.9).

**Dizüstünün günlük kullanımına etkisi.** `apply` yeniden başlatmayı beklemez: önyükleme parametreleri dışındaki her ayar o anda, açık olan normal oturumda da geçerli olur ve `revert`'e ya da yeniden başlatmaya kadar kalır. `gstack-rt.service` ile bu süre hücrenin çalıştığı süredir.

| Konu | Etki |
|---|---|
| Hız | Azami saat P'de 5,0 → 2,1 GHz, E'de 3,7 → 1,5 GHz; bütün programlar yavaşlar. RT girdisiyle açılışta masaüstü ayrıca yalnızca CPU 8–9'da koşar |
| Bellek | 256 MB (128 × 2 MB) büyük sayfalara ayrılır |
| Boşta ısı ve fan | CPU 0, 2, 4–7, 10, 11 yalnızca POLL ve C1'e iner (C1 1 µs, C2 127 µs, C3 1048 µs: `/sys/devices/system/cpu/cpu0/cpuidle/state*/latency`; sınır 1 µs), saat boşta da düşmez. Boşta ısı ve güç artar; miktarı ölçülmedi. Tam yükte ≈ 79 °C (2.2) |
| Pil | Süre kısalır; ne kadar, ölçülmedi. `apply` pilde de çalışır, `check` şebeke yoksa sapma yazar ve `realtime: strict` süreci başlamaz |
| Ses | RT girdisiyle ses kesmesi ve ses sunucusu CPU 8–9'dadır. Kesilme olup olmadığı ölçülmedi. Bluetooth kulaklık SDR ile aynı xHCI'dedir, hücre çalışırken kullanılmaz |
| Uyku ve uyanma | Bu makinede yalnızca `s2idle` vardır (`/sys/power/mem_sleep`). Ayarların uyanmadan sonra kaldığı ölçülmedi; xHCI kesmesinin numarası ve CPU'su, saat sınırları ve `irqbalance` değişmiş olabilir. Uyanınca `rt.sh check <plan>`, sapma varsa yeniden `apply`; ilk değerler korunur. Hücre çalışırken uyku denenmedi |
| Güç profili | `power-profiles-daemon` ve `thermald` çalışıyor (`pgrep`); profil değişince saat ayarlarına dokunup dokunmadıkları ölçülmedi. Değiştirdikten sonra `check` |

---

## 3. RF soyutlaması

### 3.1 Arayüz (`src/radio/api/radio.h`)

```cpp
namespace gstack::radio {

struct RadioConfig {
  double sample_rate_hz, master_clock_hz;
  double tx_freq_hz, rx_freq_hz, tx_gain_db, rx_gain_db;
  double tx_bandwidth_hz, rx_bandwidth_hz;     // 0: sürücü seçer
  std::string rx_antenna;                      // TX/RX | RX2
  std::string clock_source, time_source;       // internal | external
  std::string wire_format;                     // sc16 | sc12
  uint32_t samples_per_packet;                 // slotun tam böleni (1.2)
  uint32_t slot_samples;
  uint32_t tx_lead_samples, tx_tail_samples;   // burst payı (1.3)
  uint32_t tx_min_lead_us;                     // daha az kalmışsa transmit late döner
  int32_t  tx_rx_offset_samples;               // kalibrasyon (3.4); configs/radio, fs başına
  std::string device_args;
};

class ChannelHub;                              // src/radio/loopback (3.2)
struct RadioEnv {                              // src/gnb doldurur; sürücü yalnız kendi alanını okur
  const SlotClock* clock;                      // uhd: konak zamanı ↔ örnek zamanı
  SlotClock::Mode time;                        // loopback, file: radio.time (4.7); loopback'te hub'ın kipiyle aynı olmalıdır
  const rt::ThreadSpec* usb_evt;               // uhd: multi_usrp::make bu ayarla çağrılır (2.4)
  const rt::ThreadSpec* uhd_log;               // uhd: günlük thread'leri bu ayarla doğar (2.4)
  std::shared_ptr<ChannelHub> hub;             // loopback
  uint32_t hub_endpoint;                       // loopback: 0 gNB, 1.. test UE'si
  std::string rx_path, tx_path;                // file: SigMF
};

struct RadioCaps {
  double actual_sample_rate_hz, actual_master_clock_hz;
  uint32_t rx_packet_samples;                  // gerçekleşen paket boyu; receive bu boyla çağrılır
  bool     realtime;                           // false: adımlı zaman
};

enum class RxStatus : uint8_t { ok, gap, timeout, restarted, stopped, device_error };
struct RxResult { RxStatus status; SampleTime time; uint32_t lost_samples; };

struct TxRange { uint32_t begin, end; };       // chunk içindeki yayın aralığı
struct TxChunk {
  SampleTime time;
  std::span<const cs16> samples;               // bir slot
  std::array<TxRange, 2> active;               // burst payı dahil
  uint8_t n_active;                            // 0: sessiz slot
  bool burst_continues;                        // son aralık sonraki slotta sürer
};
enum class TxStatus : uint8_t { ok, late, timeout, stopped, device_error };   // late: slot gönderilmedi, yalnız o kaybolur

// tx_late: gönderildi, FPGA'ya zamanından sonra ulaştı (TIME_ERROR)
enum class RadioEventType : uint8_t { tx_late, tx_underflow, tx_sequence_error, burst_ack,
                                      rx_overflow, rx_sequence_error, ref_unlocked, lo_unlocked };
struct RadioEvent { RadioEventType type; SampleTime time; };

class Radio {
 public:
  virtual ~Radio() = default;
  virtual Result<RadioCaps> open(const RadioConfig&) = 0;       // kurulum thread'i
  virtual Result<void> start(SampleTime first_rx) = 0;          // kurulum thread'i; radio-* thread'leri dururken
  virtual void stop() noexcept = 0;                             // kurulum thread'i; radio-* thread'leri dururken
  // Yalnız radio-rx. deadline_ns: SlotClock ekseni. Aşılırsa timeout; dst değişmez
  virtual RxResult receive(std::span<cs16> dst, int64_t deadline_ns) noexcept = 0;
  virtual TxStatus transmit(const TxChunk&) noexcept = 0;       // yalnız radio-tx
  // Yalnız radio-evt. En çok timeout_ms bloklar; false: olay yok. ref/lo kilidini 1 s'de bir kendisi okur
  virtual bool wait_event(RadioEvent&, uint32_t timeout_ms) noexcept = 0;
};

Result<std::unique_ptr<Radio>> make_radio(std::string_view driver, const RadioEnv&);   // uhd | file | loopback

}  // namespace gstack::radio
```

Sözleşme:
- `start(first_rx)`: ilk RX örneğinin `SampleTime`'ı; gNB'de −N_TA (2.5). Aygıt, bu ana karşılık gelen gelecekteki slot sınırında akışa başlar. Gerçek zamanlı kipte ilk paketin zamanı doğrulanmadan dönmez (1.3). Akış daha sonraki bir slot sınırında başlamak zorunda kaldıysa ilk `receive` `restarted` döner. **Adımlı kipte ilk paketi beklemez**, hemen döner: aynı thread'in önce diğer uçları başlatması gerekebilir.
- **Yeniden başlatma** aynı nesnede `stop`, `open`, `start`'tır; yeni nesne kurulmaz.
- **`stop`:** kurulum thread'inden, `radio-*` thread'leri dururken çağrılır. Adımlı kipte `receive` süre sınırı olmadan bekler ve kendi başına bitemez; bu yüzden `loopback` ve `file` sürücülerinde `stop` başka bir thread'den, bekleme sürerken de çağrılabilir: bekleyen `receive` ve `transmit` `stopped` döner, `stop` onlar bitince döner.
- `receive`: `time`, her zaman istenen aralığın gerçek başlangıcıdır. `gap`: aralığın tamamı veya bir kısmı kayıptır, sıfırla doldurulur ve `lost_samples` döner; birden çok paketlik boşluk, çağrı başına bir paket olarak verilir. `restarted`: akış yeniden başlatıldı; **veri taşımaz**, `dst` değişmez, `time` yeni akışın ilk örneğidir. Sürücü, zamanını doğruladığı ilk paketi kendi tamponunda tutar ve sonraki `receive` çağrısında verir. Taşma işlenirken `deadline_ns` aşılabilir (1.3).
- `transmit` her slot için çağrılır, sessiz slotta `n_active = 0`. `active` aralıkları burst payını (`tx_lead`, `tx_tail`) içerir ve `TddPattern`'den açılışta hesaplanır; pay örnekleri sıfırdır. UHD sürücüsü burst sınırlarını `active` ve `burst_continues`'tan, adımlı sürücü zaman ilerlemesini çağrıdan çıkarır.
- **Burst payı.** Her burst, slot başından `tx_lead` önce başlayan sıfır örneklerle açılır. Payı kimin verdiği iki duruma ayrılır: burst içinde `late` dönen slottan sonra **sürücü** verir ve sonraki slot yayınlanır (1.3), çünkü slotun çağrısı bitmiştir ve `src/gnb` payı artık gönderemez; diğer bütün burst'lerde (hücre açılışı, yeniden başlatma, geç kalan pay) **`src/gnb`** verir: önceki slotun `active` aralığı [N − `tx_lead`, N), `burst_continues = true`. Pay yetişmezse o slot feda edilir, `SlotMissed` yazılır ve burst bir sonraki DL slotuyla açılır. Sürücü, payla açılmış burst'e ikinci pay eklemez.
- `TxStatus::late` ile `RadioEvent::tx_late` ayrıdır: ilki konakta, `send()` öncesinde saptanır ve örnek gönderilmez; ikincisi FPGA'nın geç bulduğu pakettir. İkisi de slot başına bir kez `slot_lost_tx`'e girer (1.3). `late` yalnız kendi slotunu kaybettirir; burst içindeyse aynı slot için `tx_underflow` da gelebilir.
- `wait_event` bloklar: UHD'de `recv_async_msg(md, 0.1)`. Bekleme sırasında kilit tutulmaz. Kapanışta `radio-evt` en geç 100 ms'de döner.
- `receive`/`transmit` bellek ayırmaz ve istisna atmaz.

### 3.2 Sürücüler

| Sürücü | RX kaynağı | TX hedefi | Zaman |
|---|---|---|---|
| `uhd` | B206mini-i | B206mini-i | Gerçek (aygıt saati) |
| `file` | SigMF `ci16_le` ([SIGMF]) | SigMF `ci16_le`; gerçek zamanlı kipte dosyaya sürücünün OTHER öncelikli `file-writer` thread'i yazar; planda (4.9) yer almaz, kurulum thread'inin CPU'larında koşar | Gerçek veya adımlı |
| `loopback` | `ChannelHub` üzerinden karşı uçların TX'i | `ChannelHub` | Gerçek veya adımlı |

```cpp
namespace gstack::radio {
struct ChannelLink {
  uint32_t delay_samples; float gain_db, cfo_hz, noise_dbfs;
  uint8_t tdl_profile; float doppler_hz;
  float    erase_probability;                  // 0–1; bir bloğun silinme olasılığı, 0: kayıp yok
  uint32_t erase_samples;                      // blok boyu, örnek; olasılık > 0 ise ≥ 1 (ör. slot_samples)
};
class ChannelHub {                             // N uç; uçları sürücüler paylaşır
 public:
  static constexpr uint32_t kMaxEndpoints = 64, kMaxLead = 454'528;         // kMaxLead: aşağıda
  static Result<std::shared_ptr<ChannelHub>> create(uint32_t endpoints, uint32_t sample_rate_hz, uint64_t seed,
                                                    SlotClock::Mode mode = SlotClock::Mode::stepped);
  // Üçü de akış başlamadan önce. Geçersiz bağlantı ChannelPort::attach'te hata olarak döner
  void set_link(uint32_t from, uint32_t to, const ChannelLink&) noexcept;
  void add_fault(uint32_t endpoint, const Fault&) noexcept;
  void expect_restart(uint32_t endpoint) noexcept;                          // yalnız adımlı kip
};
enum class FaultType : uint8_t { rx_gap, rx_overflow, rx_delay, tx_late, tx_time_error, tx_underflow,
                                 tx_sequence_error, ref_unlocked, lo_unlocked, device_error };
struct Fault { FaultType type; SampleTime time; uint32_t samples = 1; uint32_t delay_ns = 0; };   // [time, time + samples)

enum class PortStatus : uint8_t { ok, stopped, overrun };
class ChannelPort {                            // hub'ın bir ucu: loopback sürücüsü ve ZMQ köprüsü bununla bağlanır
 public:
  static constexpr uint32_t kMaxSamples = 1u << 17;                         // tek receive veya reserve
  static Result<ChannelPort> attach(std::shared_ptr<ChannelHub>, uint32_t endpoint);
  std::span<const Fault> faults() const noexcept;
  Result<SampleTime> start(SampleTime first, uint32_t step);                // ilk alınacak örnek: first veya first + m · step
  void stop() noexcept;                                                     // her thread'den
  bool is_started() const noexcept;
  PortStatus receive(SampleTime, std::span<cs16>) noexcept;                 // alan thread
  void skip_to(SampleTime) noexcept;
  SampleTime sent() const noexcept;                                         // gönderen thread: reserve → put… → commit
  PortStatus reserve(SampleTime begin, SampleTime end) noexcept;
  void put(SampleTime, std::span<const cs16>) noexcept;                     // put edilmeyen örnek sessizliktir
  void commit(SampleTime end) noexcept;
  int64_t mono_at(SampleTime) const noexcept;                               // gerçek zamanlı kip
  bool sleep_until(int64_t mono_ns) noexcept;
};

struct HubSettings {                           // configs/radio dosyasının `loopback` bölümü; bind() ve make_hub() ile
  struct Link { uint32_t from, to; ChannelLink link; };
  uint32_t endpoints; uint64_t seed; std::vector<Link> links; std::vector<uint32_t> expect_restart;
};
}  // namespace gstack::radio
```

- **ZMQ köprüsü** (`src/radio/zmq/`): `ChannelHub`'a bağlı ayrı bir uçtur, `Radio` sürücüsü değildir. Bağımsız test UE'sini (OAI nrUE, ayrı süreç) kanala bağlar; UE başına bir REQ/REP çifti vardır, örnekler `cf32`'dir. DL bütün uçlara gider, UL toplanır; kayıp, kazanç ve gecikme hub'dan gelir. gNB tarafı `loopback` sürücüsüyle çalışır ve köprüyü bilmez. Yalnızca testte derlenir (`GSTACK_ENABLE_ZMQ`; iş paketi F5, `phy.md` 8.1).
- Uç çifti başına gecikme, kazanç, CFO, AWGN, TDL sönümleme (`tdl_profile` 0: düz kanal). Rastgelelik tohumu yapılandırmadan gelir; aynı tohum aynı sonucu verir. Bağlantısı kurulmayan uçlar birbirini duymaz.
- **TDL sönümleme:** `tdl_profile` 1 = TDLA30, 2 = TDLB100, 3 = TDLC300 ([104] Tablo G.2.1.1-2, -3, -4); Doppler spektrumu klasiktir. Ortalama güç kazancı 1'dir: `gain_db` bağlantının ortalama kazancı kalır.
  - **Gecikme:** yollar örneklerin arasına düşer ve 16 katsayılı süzgeçle yerleştirilir. İlk yol bu yüzden `delay_samples` + 7 örnekte oluşur (`kFadingDelay`; 20 MHz'te 304 ns, 40 MHz'te 152 ns, hesap). Zaman ölçen testler (P8, P9, TA) bu 7 örneği beklenen gecikmeye ekler; düz kanalda ek gecikme yoktur.
  - **Doppler sınırı:** `doppler_hz` ≤ fs / 16 384 (tam sayıya aşağı yuvarlanır: 20 MHz'te 1406, 40 MHz'te 2812 Hz; hesap). 0 kanalı dondurur.
  - **Güç doğruluğu:** |f| ≤ 0,414 · fs içinde her frekansta 0,1 dB (hesap: en çok 0,08 dB); 40 MHz'te 106 RB'nin kenarı 19,08 / 46,08 = 0,414'tür (hesap). Bandın dışında süzgeç zayıflatır. Bant ortalamasında ölçülen sapma ≤ 0,02 dB (`radio_fading_statistics_test`).
  - **Tap sınırı 64:** 122,88 MS/s'de TDLC300 74 tap ister ve bağlantı reddedilir.
  - **Hız:** alıcının 0,5 ms'lik bir slotu, gürültüyle, µs: ölçülen (P çekirdeği, 3,6 GHz) / sabit frekansta (2,1 GHz, 2.2; hesap: · 3,6 / 2,1). `radio_fading_bench`, `release`, CPU 2'ye sabit, CPU 3 boş, 5 yinelemenin ortancası.

    | | Düz | TDLA30 | TDLB100 | TDLC300 | TDLC300, CFO ile |
    |---|---|---|---|---|---|
    | 20 MHz | 20 / 33 | 86 / 147 | 97 / 167 | 158 / 271 | 236 / 405 |
    | 20 MHz, 2 bağlantı | — | 159 / 273 | 180 / 309 | 302 / 518 | — |
    | 40 MHz | 42 / 71 | 220 / 377 | 267 / 458 | 379 / 650 | 590 / 1011 |
    | 40 MHz, 2 bağlantı | — | 396 / 679 | 501 / 859 | 723 / 1239 | — |

    Süreler bağlantı başınadır ve alıcıya gelen bağlantılarla toplanır. 40 MHz'te 1 gNB + 2 UE (gNB alıcısında iki bağlantı) sabit frekansta hiçbir TDL profilinde gerçek zamana (500 µs) sığmaz ve adımlı kipte koşulur; 3,6 GHz'te yalnız TDLA30 sığar.
- **Belirlenimcilik:** kanal hesabı tam sayılıdır ve yalnızca örnek zamanına bağlıdır. Aynı tohum ve girdi; mimariden, paket boyundan ve thread sayısından bağımsız olarak bayt bayt aynı sonucu verir.
- **Seviye:** 0 dBFS, karmaşık örneğin ortalama gücünün |x|² = 32768² olmasıdır. `noise_dbfs` alıcıda, bütün örnekleme bandındaki gürültü gücüdür; bir alıcıya gelen bağlantıların gürültüleri güç olarak toplanır. Verilmezse gürültü yoktur. S sinyalin aynı ölçekteki gücü ise RE başına SNR = S − N + 10 · log10(N_FFT / N_SC) dB'dir (hesap: gürültü N_FFT, sinyal N_SC alt taşıyıcıya dağılır; 20 MHz, 51 RB: 768 / 612 → +0,99 dB).
- **Sınırlar:** gecikme ≤ 65 536 örnek; bir alıcıya gelen kazançların genlik toplamı ≤ 32 (30 dB); bir alıcının toplam gürültüsü ≤ 10 dBFS; en çok 64 uç.
- **Planlı hata:** `add_fault`, gerçek aygıtın hatalarını örnek zamanında yineler; F4'ün hata yolları SDR'siz böyle sınanır. Yayın hatalarının olayları ve kayıpları 1.3'teki tabloya uyar.
- **Yeniden başlatma:** adımlı kipte duran uç, son örneğinden sonra sessiz sayılır ve diğerleri onsuz sürer; o uç artık başlatılamaz (`start` hata döner), çünkü ne zaman döneceği duvar saatine bağlı olurdu. `expect_restart` verilmişse diğerleri onun yeniden başlamasını veya nesnesinin yok edilmesini bekler.
- **Gönderme payı:** adımlı kipte gönderen uç, kendisini dinleyen uçtan en çok `kMaxLead` = 454 528 örnek (46,08 MS/s'de 19,7 slot; hesap: 2¹⁹ halka − 65 536 gecikme − 4096 tap − 128 blok payı) ileri gidebilir, sonra bekler. Hem alıp hem gönderen tek thread kendi alımının bundan fazla önüne geçerse kendini bekler ve durur.
- **Kayıp:** örnek ekseni `erase_samples`'lık bloklara bölünür. Silinen blokta sinyal sıfırlanır, gürültü kalır; örnek sayısı ve zaman değişmez, bu yüzden ZMQ akışı da kopmaz. Bloklar gönderim zamanında sayılır (0'dan): gecikmeli bağlantıda da bir slot bütün olarak silinir. Karar tohum, uç çifti ve blok numarasından hesaplanır: aynı tohumda aynı bloklar silinir. İş paketi I4 bu alanı kullanır.
- Hub'ı `src/sim` veya `src/gnb` kurar, her uca `RadioEnv.hub` ve `hub_endpoint` ile verir.
- Kanal hesabı uç sayısı kadar iş parçacığı kullanmaz; adımlı kipte çağıran thread'de yapılır.

### 3.3 Zaman kipleri

| Kip | Davranış | Kullanım |
|---|---|---|
| `realtime` | `receive`, örnek zamanı `CLOCK_MONOTONIC`'e göre gelince döner | Yerel gerçek zaman simülasyonu |
| `stepped` | `receive([t, t+n))`, kendisi dahil bütün uçların TX ilerlemesi ≥ t+n olana kadar süresiz bekler; bağlantılı uçta koşul ≥ t+n−gecikme'dir. Saat yoktur | CI, hata ayıklama, sanitizer; donanımdan hızlı veya yavaş çalışabilir |

- `stepped` kipte tüm zamanlayıcılar (`src/common/time`) örnek zamanından beslenir; duvar saati kullanılmaz. Böylece test sonucu makine hızından bağımsızdır.
- L2 ve L3 kodu kipi bilmez; L1'e kip `L1Options.realtime` ile verilir (`phy.md` 6.5). `RadioCaps::realtime = false`, `src/gnb`'de sıfır-slot kesimini (2.6) ve 2.8 denetimini kapatır; `WorkerPool` işçisiz kurulur (4.3), `SlotClock` adımlı kipe geçer (4.10).
- **Adımlı kipte her uç her slotu verir.** Yayını olmayan uç da `transmit`'i `n_active = 0` ile çağırır; vermeyen uç, `stop` edilene kadar herkesi bekletir. Bütün uçlar başlamadan hiçbiri ilerlemez.
- **Açılış.** İlk tikin hedef slotundan önceki slotlar için `tx_slot` hiç gelmez. `radio-tx` bu slotları beklemeden sessiz gönderir. Beklerse `radio-rx` kendi ucunun yayınını, `radio-tx` de ilk tiki bekler ve ikisi açılışta kilitlenir.
- **Olaylar** örnek zamanıyla ilerlemez. Adımlı sürücü onları döngüsünün sabit bir yerinde `wait_event(…, 0)` ile, boşalana kadar çeker; ayrı `radio-evt` thread'i beklerse olayın hangi slotta işleneceği thread zamanlamasına bağlı kalır.
- Adımlı kipte `transmit` `device_error` verirse bekleyen `receive`'i `radio-tx`, `Radio::stop()` ile bitirir. Slot s'nin olayı duruma slot s + `dl_lead_slots` + 3'te girer.
- Adımlı kipte `FrontEnd::restart()`, aygıt bırakıldıysa `radio-rx`'in son tikini (hücre durduktan sonraki 8. tik) bekler. Yeni akışın başladığı slot böylece thread'lerin hızına bağlı kalmaz.
- **Adımlı sürücü.** `stepped` kipte `radio-rx`'in gövdesi (`src/gnb/front_end/`) her slot k için sırayla:
  1. Slot k − 1'in örneklerini alır, `rx_chunk`'a yazar, `clock.observe` çağırır.
  2. `ran-slot`'un boşta olmasını bekler (`Control` onu uyandırmış olabilir), sonra tik k'yi yazar (`running` açıksa).
  3. `ran-slot`'un tiki bitirmesini, yani `IPhyPort::wait`'e dönmesini bekler.
  4. `L1::step(k + dl_lead_slots + 1)` çağırır: tikin hedef slotuna kadar bütün `TxSlot`'lar ve slot k − 1'in bütün UL sonuçları hazır olur.

  UL slotu u'nun sonuçları böylece her zaman tik u + 2'de görülür; bu, gerçek zamandaki en erken tiktir (`phy.md` 5.4). `radio-tx`, `dl_due` ≥ n olan `step` dönmüş ve `tx_slot`'ta slot n yoksa beklemez, sessiz slot gönderir (hücre çalışmıyordur).

  Hücre dururken `l2_cmd`, `ran-slot`'u `step` sırasında uyandırabilir (`ran-protocols.md` 10.2). Adımlı sürücü `ran-slot`'u bu yüzden yalnız kendi 2–3. adımında koşturur; `step` sırasında halkalara kimse yazmaz (`phy.md` 6.5).

### 3.4 TX/RX zaman düzeltmesi

`tx_rx_offset_samples`, TX yolundan RX yoluna dijital gecikmedir ve kabloyla ölçülür: TRX → zayıflatıcı → RX2, bilinen dizi yayını, çapraz korelasyon.

Zayıflatma ≥ 31,1 dB olmalıdır: TX en çok 16,06 dBm ([B206] Tablo 7), RX girişi en çok −15 dBm ([B206] Tablo 11); 16,06 + 15 = 31,06 dB (hesap). Kılavuzun "en az 30 dB" uyarısı ([UHD-B200] "Some warnings to prevent damage to the device") bu modelde yetmez. **Karar:** 40 dB sabit zayıflatıcı. Değer `fs` başına `configs/radio/` altında saklanır. Aynı düzenekte burst başı ve sonu kaydedilir: `tx_tail`'in son DL örneğini kestirmediği doğrulanır (1.3).

### 3.5 Radyo ile L1'in birleşmesi (`src/gnb`)

**Bağımlılık yönü (kural):**

```
            src/gnb  (uygulama: kurulum, radyo ön ucu, tik, durum makinesi)
           /   |    \
   radio/api  phy/api  ran/api        src/core (ayrı süreç)
        \      |      /                  |
         +-- src/common ----------------+
```

- `src/common` hiçbir modüle bağlı değildir. `radio`, `phy`, `ran` ve `core` yalnızca `common`'a ve yayımlanan `api` başlıklarına bağlanır.
- `radio` ile `phy` birbirini tanımaz: `radio` slot, TDD deseni veya L1 türü bilmez; `phy` sürücü, paket veya `Radio` türü bilmez. Ortak dil `common`'daki `cs16`, `SampleTime`, `SlotPoint` ve `SlotClock`'tur.
- `radio-rx`, `radio-tx`, `radio-evt` thread gövdeleri, tik üretimi, burst sınırı hesabı, radyo durum makinesi (1.3) ve `L1Ports`'un kurulması `src/gnb/front_end/`'dedir.

**L1 sınırı** `phy.md` 6.5'teki `L1` sınıfı ve `L1Ports`'tur. `src/gnb` ikisini kurulumda `l1_backend`'e göre bağlar (`CpuL1` veya `CudaL1`); sonrasında hangi arka ucun çalıştığını bilmez. Açılış sırası (`make_l1`, bellek, `open`, `Config`, `Start`) `phy.md` 6.5'tedir.

| `L1Ports` alanı | `src/gnb`'deki karşılığı |
|---|---|
| `rx_samples`, `tx_samples` | 20 slotluk iki `cs16` halkası (46,08 MS/s'de 1,84 MB; hesap: 20 · 23 040 · 4), `src/gnb`'nin ayırdığı `MappedRegion`'da (4.1). `radio-rx` ve `radio-tx` yalnızca `std::span<cs16>` görür; `src/radio` belleğin kaynağını bilmez. Slotun yeri: `slot_index` mod 20 |
| `rx_chunk` | Üretici `radio-rx`. Yalnızca UL sembolü içeren slotlarda paket başına bir eleman |
| `tx_slot` | Tüketici `radio-tx`. `TxChunk`'a çevrilir; burst sınırları `TddPattern`'dendir, `tx_active_mask` yalnızca denetlenir |
| `tb_dl`, `tb_ul` | `src/gnb`'nin kurduğu iki havuz; bellekleri ayrı `MappedRegion`'lardan. `tb_dl`'nin sahibi `ran-slot`'tur, L1 yalnız okur; `tb_ul`'nin sahibi L1'in `ind_ul`'a yazan thread'idir |
| `running` | Açıkken tik üretilir |
| `ran_slot`, `radio_tx` | O thread'lerin tek `Notifier`'ı |

`radio-rx` döngüsü (tik üretiminin tek yeri). İki bağımsız durum vardır: `t`, beklenen sıradaki örnek; `next_tick`, üretilecek sıradaki tik:

```
t = first_rx;  next_tick = slot(t) + 1              # slot(t) = ⌊(t + N_TA) / N⌋
döngü:
  n   = slot(t);  ofs = (t + N_TA) − n · N
  son = clock.slot_start_ns(next_tick) + 250 µs     # veriye değil, sıradaki tike bağlı
  r   = radio.receive(rx_samples[n mod 20][ofs, ofs + spp), son)
  ok, gap       : n'de UL sembolü varsa rx_chunk'a yaz, L1.ul_notifier'ı uyandır
                  t += spp;  clock.observe(t)
                  t ≥ next_tick · N − N_TA oldukça: tik(next_tick);  next_tick += 1
  timeout       : tik(next_tick);  next_tick += 1   # t değişmez
  restarted     : veri yoktur. n … slot(r.time) − 1 arasındaki UL içeren her slot için rx_chunk'a kayıp elemanı yaz
                  t = r.time
  device_error  : durum = "Yeniden başlatma"
  tik üretimi 6 slottan çok geciktiyse: durum = "Yeniden başlatma"
tik(k): running açıksa ind_slot ← Slot{target = k + dl_lead_slots + 1, …}; ran_slot'u uyandır
```

- **Saatin başlangıcı.** `src/gnb`, `SlotClock`'u radyo açılmadan önce, radyo dosyasındaki `delivery_delay_ns` ile kurar (4.10). İlk `observe`'a kadar saat örnek 0'ı kendi kuruluş anı sayar ve aygıtın eksenini bilmez: `slot_start_ns` geçmişi gösterir, `son` ve `kesim` hemen dolar, döngü veri gelmeden tik üretirdi. Bu yüzden `src/gnb`, `start(first_rx)` döndükten sonra ve `radio-*` thread'leri başlamadan önce bir kez `clock.observe(first_rx + spp)` çağırır; `start` ilk paketi almadan dönmez (3.1). Thread'lerin başlaması kadar geç kalan bu değeri ilk paketler düzeltir. Aygıt yeniden açılınca (1.3) aynı adım yinelenir. Adımlı kipte çağrı zararsızdır.
- Her k için tam bir tik üretilir, sıra bozulmaz (2.6). Zaman aşımı `next_tick`'i ilerlettiğinden sonraki `receive` gelecekteki bir ana kadar uyur; `radio-rx` (F90) aynı CPU'daki `radio-tx`'i (F88) aç bırakmaz.
- Aygıt bırakılınca tikler saatten sürer. 6 slottan çok gecikmede kaçanlar topluca yazılmaz: sıra atlanmadan, slot başına bir tik, aynı gecikmeyle sürer; hücre durunca tik kesilir.
- Geç gelen örnekler kendi slotuna yazılır; tiki verilmiş slot için ikinci tik üretilmez.
- Tik k yazılırken k − 9'dan eski, verisi gelmemiş UL slotları L1'e kayıp bildirilir; böylece bir adıma en çok 4 UL/S slotu düşer ve `phy_ul` dolmaz.
- Kayıp elemanı: `RxChunk{slot, time, first_sample, count, lost = count}`, slotun kalan örneklerini kapsar; bellek yazılmaz. L1 o slotun PDU'larını `NotProcessed` ile kapatır (`phy.md` 6.1).
- Döngü sanal zamanlı benzetimle sınandı (ölçüm A.16; 20 ve 40 MHz): 30 paketlik kayıp, 2,2 ms gecikme, taşma, iki geç `START` ve `end_of_burst`'süz durma. Tikler hep sıralı ve tektir; UHD'nin 1 ms'lik iç boşaltması dışında en geç T(k) + 250 µs'de, taşmada en geç 1055 µs'de üretilir. Hiçbir slot bildirimsiz kalmaz. `son` değeri `slot(t)`'ye bağlı olsaydı 2,2 ms'lik gecikmede döngü beklemeden dönerdi (aynı benzetim).

`radio-tx` döngüsü (slotun yayınlanıp yayınlanmadığına karar veren tek yer):

```
her slot n için, sırayla:
  DL sembolü yoksa (TddPattern): transmit(sessiz ya da yalnız burst payı); tx_slot beklenmez. Hücre yokken kesim beklenir:
                       o sırada açılan hücrenin ilk burst'ü payını bu slotta alabilir (3.1)
  kesim = clock.slot_start_ns(n) − 250 µs
  tx_slot'un sıradaki elemanına bak (try_peek), kesime kadar bekle (radio_tx.wait_until):
    eleman.slot < n  : çek; örnekleri kullanılmaz, ikinci bildirim yazılmaz
    eleman.slot = n  : örnekleri yayınla; transmit dönünce, sonucu ne olursa olsun, elemanı çek
    eleman.slot > n  : eleman kendi slotuna kadar halkada kalır; n gelmeyecek, beklemeden kaçır
    kesim doldu      : kaçır
  kaçır              : sıfır slotunu yayınla; dl_slot_missed + 1; ind_tx ← Error{DlTti, SlotMissed, slot n}
  transmit late döndü: slot_lost_tx + 1; ind_tx ← Error{DlTti, SlotMissed, slot n}
```

- `ind_tx`: `SpscRing<PhyIndication, 16>`, `radio-tx` → `ran-slot` (`phy.md` 6.1). `src/gnb` kurar; `L1Ports`'ta yer almaz, çünkü L1 bu halkayı görmez. `ran-slot`'u uyandırmaz, sonraki tikte boşaltılır.
- Slot başına en çok bir `SlotMissed` yazılır. Halka doluysa eleman düşer ve `ind_tx_dropped` artar.
- `SlotMissed` ve `dl_slot_missed`, ilk tikin hedefinden önce ve hücre yokken yazılmaz. UL slotunda `late` yalnız burst payı varsa `slot_lost_tx`'e girer. Tik geciktiyse `SlotMissed`, o slotu hedefleyen tikten önce gelebilir; L2 o slota çizelgeleme yapmaz.
- Geç yazılan `tx_slot`'un örnek alanı 20 slot sonra yeniden kullanılır; `radio-tx` onu okumadığından L1'in geç yazması yayını bozmaz.
- L1, 20 slot önceki elemanı hâlâ `tx_slot`'ta duran slotu kodlamaz (`tx_slot_dropped`): `radio-tx` o örnekleri okuyor olabilir.

---

## 4. Ortak kütüphane (`src/common`)

`phy.md` 7'deki hizalı bellek, `cf32`/`cs16` ve CPU özellik denetimi buradadır; `src/phy/common` yalnızca ızgarayı, L1 sabitlerini ve frekans bağıntılarını içerir (`phy.md` 7). `src/common` başka hiçbir modüle bağlı değildir (3.5). `asn1/`, `crypto/`, `gtpu/`, `sctp/` alt dizinlerinin içeriği `ran-protocols.md` 12'dedir ve çekirdek ağla ortaktır.

| Bileşen | Başlık | İçerik |
|---|---|---|
| Türler | `types.h` | `cs16`, `cf32`, `AlignedVector`, `StaticVector`, `kCacheLine`, `GSTACK_ASSERT`; aşağıda |
| Sonuç | `result.h` | `Result<T>`, `Result<void>`, `Error{Errc, message}`; aşağıda |
| Bellek ve kuyruk | `buffer/region.h`, `buffer/pool.h`, `buffer/buffer_ptr.h`, `buffer/spsc_ring.h`, `buffer/notifier.h` | 4.1, 4.2 |
| Yürütme | `exec/task.h`, `exec/executor.h`, `exec/worker_pool.h`, `exec/join.h` | 4.3 |
| Thread | `rt/thread.h`, `rt/thread_plan.h`, `rt/host_check.h` | `rt::Thread`, `ThreadPlan` (YAML; 4.9), 2.8 denetimleri |
| Günlük | `log/log.h` | 4.4 |
| Metrik | `metrics/metrics.h` | 4.5 |
| İzleme | `trace/trace.h` | 4.6 |
| Yapılandırma | `config/config.h` | 4.7 |
| Zaman | `time/slot_point.h`, `time/slot_clock.h`, `time/timer_wheel.h`, `time/monotonic.h` | `SampleTime`, `SlotPoint`, `SlotClock`, zamanlayıcı çarkı (4.10) |
| SIMD | `simd/cpu.h`, `simd/avx2.h`, `simd/neon.h` | Bölüm 5 |
| İşlemci | `arch/arch.h`, `arch/x86_64/`, `arch/aarch64/` | `cpu_relax`, `ticks`, `cpu_features` (5.1) |

**Temel türler** (`src/common/types.h`; dış bağımlılığı yalnızca standart kitaplıktır):

```cpp
inline constexpr size_t kCacheLine = 64;

struct cs16 {                                              // SDR örneği; bellekte i, q
  int16_t i, q;
  friend constexpr bool operator==(const cs16&, const cs16&) = default;
};
using cf32 = std::complex<float>;                          // bellekte float[2]: re, im; fftwf_complex ile aynı düzen
constexpr cf32 cmul(cf32 a, cf32 b) noexcept;              // a·b, NaN denetimsiz
constexpr cf32 cmul_conj(cf32 a, cf32 b) noexcept;         // a·b*

template <class T, size_t Align = kCacheLine> class AlignedAllocator;      // std::allocator arayüzü
template <class T> using AlignedVector = std::vector<T, AlignedAllocator<T>>;

template <class T, size_t N>                               // T trivially copyable; StaticVector de öyledir
class StaticVector {
 public:
  using value_type = T;
  StaticVector() noexcept {}                               // boş; elemanlar ilklenmez
  static constexpr size_t capacity() noexcept { return N; }
  size_t size() const noexcept;
  bool empty() const noexcept;
  bool full() const noexcept;
  void clear() noexcept;
  [[nodiscard]] bool try_push_back(const T&) noexcept;     // false: dolu, eklenmedi
  void push_back(const T&) noexcept;                       // doluysa GSTACK_ASSERT
  void pop_back() noexcept;                                // boşsa GSTACK_ASSERT
  void resize(size_t n) noexcept;                          // n ≤ N; yeni elemanlar T{} olur
  void erase_unordered(size_t i) noexcept;                 // son eleman i'ye taşınır
  T& operator[](size_t i) noexcept;                        // i < size() her derlemede denetlenir
  const T& operator[](size_t i) const noexcept;
  T* data() noexcept;
  const T* data() const noexcept;
  T* begin() noexcept;
  T* end() noexcept;
  const T* begin() const noexcept;
  const T* end() const noexcept;
};

// Programlama hatası (4.8). İşleyiciyi günlük katmanı kaydeder; kayıt yoksa stderr'e yazılır. Her durumda abort
using FatalHandler = void (*)(const char* file, int line, const char* what) noexcept;
void set_fatal_handler(FatalHandler) noexcept;
[[noreturn]] void fatal(const char* file, int line, const char* what) noexcept;
#define GSTACK_ASSERT(cond) ((cond) ? static_cast<void>(0) : ::gstack::fatal(__FILE__, __LINE__, #cond))
```

- `StaticVector` bitişik aralıktır (`contiguous_range`); `std::span<T>` ve `std::span<const T>`'ye standart kitaplığın kurucusuyla örtük dönüşür, ayrı dönüşüm işleci yazılmaz.
- `StaticVector` mesaj alanıdır: halkada tüm nesne, kullanılmayan elemanlarıyla birlikte bayt bayt kopyalanır. Sıfırlama yapılmaz; `size()` dışındaki elemanlar okunmaz.
- `cf32` çarpımında sıcak yolda `operator*` kullanılmaz: g++ `-ffast-math` olmadan `__mulsc3` çağrısı ekler (ölçüm A.15). `cmul`, `cmul_conj` veya çekirdek kullanılır.

**Sonuç** (`src/common/result.h`):

```cpp
enum class Errc : uint8_t {
  invalid_argument, out_of_range, parse_error, unsupported, not_found, invalid_state,
  no_memory, no_resource, permission_denied, io_error, timeout, internal
};
struct Error {
  Errc code;
  std::string message;                                     // İngilizce; RT yolunda boş bırakılır (bellek ayırmaz)
};

template <class T>                                         // T: taşınabilir, varsayılan kurucusu gerekmez; başvuru veya Error olamaz
class [[nodiscard]] Result {
 public:
  Result(T value) noexcept(std::is_nothrow_move_constructible_v<T>);       // örtük
  Result(Error error) noexcept;                            // örtük
  explicit operator bool() const noexcept;                 // true: değer var
  T& value() & noexcept;                                   // değer yoksa GSTACK_ASSERT
  const T& value() const& noexcept;
  T&& value() && noexcept;
  const Error& error() const noexcept;                     // hata yoksa GSTACK_ASSERT
};
template <>
class [[nodiscard]] Result<void> {
 public:
  Result() noexcept = default;                             // başarı
  Result(Error error) noexcept;
  explicit operator bool() const noexcept;
  const Error& error() const noexcept;
};
```

- Kullanım: `return Error{Errc::parse_error, "..."};`, `return value;`, `return {};` (`Result<void>`). Zincirleme işlevi veya makro yoktur; çağıran `if (!r) return r.error();` yazar.
- RT yolunda `Error{Errc::…, {}}` döner; ayrıntı günlük kaydına alan olarak yazılır.

### 4.1 Bellek havuzu

```cpp
class BufferPool;
struct alignas(kCacheLine) BufferBlock {                   // 64 baytlık başlık; yük hemen ardındadır
  std::atomic<uint32_t> refs;
  uint32_t     capacity;                                   // yük boyu, bayt
  BufferPool*  pool;
  BufferBlock* next;                                       // serbest liste / iade yığını
  std::atomic<uint32_t> generation;                        // her try_acquire'da + 1; yalnız sahip yazar
  uint8_t* data() noexcept;
};
struct BufferRef {                                         // halkada taşınan tek başvuru hakkı (phy.md 6.1); elle kurulmaz
  BufferBlock* block; uint32_t offset, len;
#if GSTACK_BUFFER_CHECK
  uint32_t generation;                                     // hakkın alındığı andaki blok nesli
#endif
};

class BufferPtr {                                          // tek hakkın RAII sahibi; yalnız taşınır
 public:
  BufferPtr() noexcept = default;
  BufferPtr(BufferPtr&&) noexcept;
  BufferPtr& operator=(BufferPtr&&) noexcept;
  ~BufferPtr();                                            // hakkı bırakır
  static BufferPtr adopt(BufferRef) noexcept;              // hakkı üstlenir
  [[nodiscard]] BufferRef share() const noexcept;          // sayaç + 1; yeni hak
  [[nodiscard]] BufferRef release() noexcept;              // kendi hakkını verir, nesne boşalır
  void reset() noexcept;
  void set_window(uint32_t offset, uint32_t len) noexcept; // blok içindeki geçerli aralık
  std::span<uint8_t> bytes() const noexcept;
  const BufferBlock* block() const noexcept;               // salt okur: hak alınıp verilmez
  uint32_t offset() const noexcept;
  explicit operator bool() const noexcept;
};
class BufferView {                                         // kopyalanır; her kopya bir hak tutar
 public:
  BufferView(const BufferPtr&, uint32_t offset, uint32_t len) noexcept;   // offset: pencere başına göre
  BufferView(const BufferView&) noexcept;
  BufferView& operator=(const BufferView&) noexcept;
  ~BufferView();
  BufferView subview(uint32_t offset, uint32_t len) const noexcept;
  [[nodiscard]] BufferRef share() const noexcept;          // sayaç + 1; görünümün aralığını taşıyan, halkaya konabilen yeni hak
  std::span<uint8_t> bytes() const noexcept;
};
enum class PageSize : uint8_t { k4K, k2M };                // configs/host/<makine>.yaml: page_size
class MappedRegion {                                       // mmap + ön dokunma + mlock; sayfa hizalı, boyu sayfanın katı; taşınır
 public:
  static Result<MappedRegion> create(size_t bytes, PageSize);
  MappedRegion(MappedRegion&&) noexcept;
  MappedRegion& operator=(MappedRegion&&) noexcept;
  ~MappedRegion();
  std::span<std::byte> bytes() noexcept;
};

class BufferPool {
 public:
  static size_t required_bytes(uint32_t block_bytes, uint32_t count) noexcept;
  static Result<std::unique_ptr<BufferPool>> create(std::string_view name, uint32_t block_bytes, uint32_t count,
                                                    std::span<std::byte> memory);   // sahibi çağırandır, havuzdan uzun yaşar
  std::span<std::byte> memory() const noexcept;            // tüm bölge; L1 open'da kendi aygıtına tanıtır
  void bind_owner() noexcept;                              // sahip thread, başlarken bir kez
  [[nodiscard]] BufferPtr try_acquire() noexcept;          // yalnız sahip thread; boşsa boş BufferPtr
  void give_back(BufferBlock*) noexcept;                   // her thread; sayacı 0 yapan çağırır
};
```

- Sahip: havuzdan blok alan tek thread. `bind_owner()` thread kimliğini yazar; başka thread'in `try_acquire` çağrısı `GSTACK_ASSERT`'tir.
- **İade: havuz başına bir atomik yığın.** Sayacı sıfırlayan thread bloğu CAS ile yığının başına ekler. **Sahip thread bunun istisnasıdır:** kendi bıraktığı son hakta bloğu atomik işlem yapmadan yerel serbest listesine koyar; blok önbellekte sıcakken yeniden kullanılır. Sahip, yerel serbest listesi bitince yığının tamamını tek `exchange` ile alır. Tek tek çekme olmadığından ABA sorunu yoktur.
  - Thread başına iade halkası **yoktur**: halka sayısı, derinliği ve thread kaydı gerekmez; bağlantı blok başlığındadır, bu yüzden iade hiçbir zaman dolmaz.
  - 4 iade thread'i ve 1 sahiple sınandı (2 milyon blok; TSan altında 400 bin): kayıp ve çift blok yok, uyarı yok (ölçüm A.12).
- **Bellek dışarıdan verilir.** Uygulama (`src/gnb`, `gstack-core`) `MappedRegion` ayırır ve havuza yalnızca aralığı geçirir. `CudaL1` aynı aralığı `open`'da GPU'ya tanıtır (`orin-nx.md` 4.2); `src/common` CUDA'ya bağlanmaz ve belleğin GPU'dan erişilip erişilmediğini bilmez. Aralık küçük veya 64 bayta hizasızsa `create` hata döner.
- Blok başlığı ile yük ayrı 64 baytlık satırlardadır: GPU'nun yazdığı veri ile CPU'nun yazdığı sayaç aynı satırı paylaşmaz.
- `MappedRegion::create`: 2 MB sayfa alınamazsa 4 KB sayfa ve `madvise(MADV_HUGEPAGE)` ile sürer, `mlock` başarısızsa bölge kilitsiz kalır; ikisi de `warn` yazar, hata değildir. `strict` kipte bu eksikleri 2.8 denetimi yakalar.
- Çalışma anında bellek ayrılmaz. Havuz, bloklarını tutan tüm thread'lerden sonra yıkılır; yıkıcı eksik blok bulursa `GSTACK_ASSERT`.
- Havuz boşsa çağıran işi düşürür, `pool_exhausted{pool}` artar. RT yolunda bekleme yoktur.
- **Bırakma ve çift bırakma.** Sayaç `fetch_sub(1, acq_rel)` ile azalır; önceki değer 1 ise blok iade edilir, 0 ise `GSTACK_ASSERT`. Bu denetim her derlemededir.

| Hata | Her derleme | `GSTACK_BUFFER_CHECK = 1` |
|---|---|---|
| Aynı hak iki kez bırakıldı, blok havuzda | Önceki değer 0: `GSTACK_ASSERT` | Aynı |
| Aynı hak iki kez bırakıldı, blok yeni sahibine verilmiş (sayaç ≥ 1) | Anında yakalanmaz; yeni sahip kendi hakkını bırakınca sayaç 0'dan düşer | `BufferRef.generation` ≠ `block->generation`: `GSTACK_ASSERT` |
| Bırakılmış hakla `adopt`, `share`, `bytes` | Yakalanmaz | Aynı nesil denetimi |
| Sızıntı | Havuzun yıkıcısı | Aynı |

  `GSTACK_BUFFER_CHECK`, `dev`, `asan` ve `tsan` preset'lerinde 1, `release`'te 0'dır ve tüm hedeflere aynı verilir (`gstack_options`): `BufferRef` 16 bayttan 24 bayta çıkar. Boyu denetleyen `static_assert`'ler bunu hesaba katar.
- Sahiplik kuralları `phy.md` 6.1, L2/L3 havuz boyları `ran-protocols.md` 9.1'dedir. Boylar yapılandırmadan gelir, toplam açılışta günlüğe yazılır.

### 4.2 Kuyruklar

```cpp
template <class T, size_t N>                               // N ikinin kuvveti; N elemanın tamamı kullanılır. T trivially copyable
class SpscRing {
 public:
  [[nodiscard]] bool try_push(const T&) noexcept;          // yalnız üretici
  [[nodiscard]] size_t free_slots() const noexcept;        // yalnız üretici; en az bu kadar try_push başarılı olur
  [[nodiscard]] bool try_peek(T&) noexcept;                // yalnız tüketici; sıradaki elemanı okur, halkada bırakır
  [[nodiscard]] bool try_pop(T&) noexcept;                 // yalnız tüketici
  [[nodiscard]] bool try_pop_wiped(T&) noexcept;           // try_pop; yuva üreticiye sıfırlanmış döner (anahtar taşıyan halka)
  [[nodiscard]] size_t size() const noexcept;              // yalnız tüketici; en az bu kadar try_pop başarılı olur
};

class Notifier {                                           // tek tüketici thread
 public:
  explicit Notifier(uint32_t spin_us = 5) noexcept;        // 0: yoklama yok, doğrudan futex (4.9)
  uint32_t prepare() const noexcept;                       // halkalar boşaltılmadan önce çağrılır
  void notify() noexcept;                                  // üretici: halkaya yazdıktan sonra; bekleyen varsa futex uyandırır
  void wait(uint32_t seen) noexcept;                       // en çok spin_us cpu_relax(), sonra futex
  bool wait_until(uint32_t seen, int64_t mono_ns) noexcept;   // CLOCK_MONOTONIC mutlak; false: süre doldu
};
```

- Kapasite tam **N**'dir; boş ile dolu, sarmayan 64 bit indekslerin farkıyla ayrılır, boş bırakılan yuva yoktur. Boş halkada `free_slots() = N`'dir.
- Üretici ve tüketici indeksleri ayrı önbellek satırındadır; karşı tarafın indeksi yerel kopyada tutulur, böylece her işlemde satır taşınmaz. `free_slots()` yerel kopya yetmezse gerçek indeksi okur.
- Eleman halka dışındaki bir belleği gösteriyorsa (`tx_slot` → `tx_samples`) tüketici onu `try_peek` ile okur ve belleğe son erişiminden sonra çeker; üretici, eleman halkadan çıkmadan o belleğe yazmaz. `free_slots()`'taki acquire sırayı kurar.
- İki elemanı birlikte yazmak zorunda olan üretici (`Crc` + `RxData`, `phy.md` 6.1) önce `free_slots() ≥ 2` koşulunu arar; tek üretici olduğundan yer sonradan azalmaz.
- Çok üreticili kuyruk yoktur: birden çok üretici, üretici başına bir `SpscRing` kullanır (4.3). Çalınabilir işçi kuyruğu `WorkerPool`'un iç yapısıdır.
- Dolu kuyruk hatadır, bekleme değildir: `try_push` `false` dönerse sayaç artar ve olay kaydedilir. L1–L2 halkalarında dolu halkanın sonucu `phy.md` 6.1'dedir.
- Tüketici sırası: `seen = n.prepare()`; tüm halkaları boşalt; iş yoksa `n.wait(seen)`. Bu sırayla uyandırma kaybolmaz; taslak 200 000 ping-pong turunda TSan ve ASan altında doğrulandı, `wait_until` en çok 16 µs geç döndü (ölçüm A.4).
- **Uyku sayısı kuralı:** `Notifier`'ın tek 64 bitlik atomik sözcüğünün üst yarısı bildirim sayacı, alt yarısı uyuyan sayısıdır; futex yalnızca üst yarıdır.
  - Bekleyen, uyumadan önce kendini sayar ve kaydını **yalnızca kendisi**, uyanınca siler. `notify()` sayacı artırır; aynı işlemde okuduğu uyuyan sayısı 0 değilse futex uyandırır, 0 ise sistem çağrısı yapmaz.
  - Kaydı uyandıran silmez: silip `FUTEX_WAKE`'ten önce kesilseydi sonraki bildirimler uyuyan görmez, tüketici, kesilen düşük öncelikli thread yeniden koşana kadar uyurdu. Bedeli: tüketici uyanıp kaydını silene kadar gelen her bildirim bir sistem çağrısı yapar.
  - Bekleyenlerin girip çıkması futex'in karşılaştırdığı yarıyı değiştirmez; birden çok bekleyen birbirini yeniden denemeye zorlamaz.
- **Yoklama ve eşit öncelik:** aynı CPU'da eşit öncelikli iki thread'de (`ran-slot`, `l1-dl`) `spin_us = 0`'dır. Yoklayan `SCHED_FIFO` thread'i eşitine CPU'yu bırakmaz; futex'te uyuyan bırakır.
- Bir thread'in beklediği tüm üreticiler aynı `Notifier`'ı uyandırır. Hangi halkanın kimi uyandırdığı `phy.md` 6.1'dedir.

#### Halkayı ve soketi birlikte beklemek: `FdNotifier`

`ran-up` ve `ran-cp` hem soket hem halka bekler (`ran-protocols.md` 11); futex `epoll`'a eklenemez. `FdNotifier` (`buffer/fd_notifier.h`) `Notifier` ile aynı protokoldür, uyandırması `eventfd`'ye yazmaktır:

```cpp
class FdNotifier {                                         // tek tüketici thread
 public:
  static Result<std::unique_ptr<FdNotifier>> create();     // eventfd, EFD_NONBLOCK | EFD_CLOEXEC
  int fd() const noexcept;                                 // epoll'a EPOLLIN ile, seviye tetikli eklenir
  void notify() noexcept;                                  // her üretici; engellemez
  uint32_t prepare() const noexcept;                       // halkalar boşaltılmadan önce
  [[nodiscard]] bool arm(uint32_t seen) noexcept;          // kaydolur; false: prepare'den beri bildirim var, uyuma
  void disarm() noexcept;                                  // epoll_wait'ten sonra her durumda: kaydı siler, eventfd'yi boşaltır
};
```

- Tüketici sırası: `seen = prepare()`; halkaları ve soketleri boşalt; iş yoksa `sleep = arm(seen)`, `epoll_wait(…, sleep ? süre : 0)`, `disarm()`.
- `core-ctrl` ve `core-upf` iki uyanma arasında kayıtlı kalır: `fd()` okunabilir olunca `disarm()`, `prepare()`, boşaltma, `arm(seen)`; `arm` `false` dönerse tüketici `notify()` ile kendini uyandırır. Halka, `fd()` beklenmeden de boşaltılabilir.
- `notify()` yalnızca kayıtlı tüketici varsa yazar; uyanık tüketicide sistem çağrısı yoktur. Kaydı yalnızca tüketici siler (yukarıdaki uyku sayısı kuralı).
- Yazmanın tek olağan hatası `EAGAIN`'dir (sayaç dolu); tanıtıcı o anda zaten okunabilirdir, bildirim kaybolmaz.
- Yazmadan önce kesilen üreticinin geç yazması tüketiciyi bir kez boşuna uyandırır, tekrarlamaz.

### 4.3 Yürütme

```cpp
template <size_t N>                                        // src/common/exec/task.h
class InplaceTask {                                        // void(uint32_t worker) noexcept
 public:
  InplaceTask() noexcept = default;                        // boş; çağrılırsa GSTACK_ASSERT
  template <class F>                                       // örtük. Derlemede denetlenir: sizeof(F) ≤ N, hiza ≤ 16,
    requires(!std::same_as<std::remove_cvref_t<F>, InplaceTask>)             // trivially copyable, noexcept çağrılabilir
  InplaceTask(F f) noexcept;
  void operator()(uint32_t worker) noexcept;
  explicit operator bool() const noexcept;
};
using Task = InplaceTask<48>;                              // heap kullanmaz, trivially copyable; sizeof(Task) = 64

class Executor {
 public:
  virtual ~Executor() = default;
  // producer: çağıranın bu yürütücüdeki üretici numarası; tek üreticili yürütücüde 0
  [[nodiscard]] virtual bool execute(Task, uint32_t producer) noexcept = 0;   // false: yer yok, iş alınmadı
};

class SerialExecutor final : public Executor {             // tek tüketici thread
 public:
  static constexpr size_t kMaxProducers = 8, kDepth = 64;  // üretici başına bir SpscRing<Task, 64>
  SerialExecutor(uint32_t producers, Notifier& wake) noexcept;   // wake: tüketici thread'in tek Notifier'ı
  [[nodiscard]] bool execute(Task, uint32_t producer) noexcept override;
  size_t run_pending() noexcept;                           // yalnız tüketici; halkaları sırayla yoklar, çalışan iş sayısı
};

class JoinCounter {
 public:
  void arm(uint32_t n, Executor& next, Task done) noexcept;
  void complete_one(uint32_t worker) noexcept;             // son çağrı: next.execute(done, worker)
};

class InlineExecutor final : public Executor {             // çağıranda hemen çalıştırır; hep true
 public:
  [[nodiscard]] bool execute(Task, uint32_t producer) noexcept override;
};
```

| Gerçekleme | Üretici → tüketici | Kuyruk | Kullanım |
|---|---|---|---|
| `SerialExecutor` | Üretici başına bir halka → 1 | `SpscRing<Task, 64>` × üretici | `l1-ul`: LDPC işçilerinden TB bitişi |
| `WorkerPool` | 1 → N | İşçi başına çalınabilir halka, 128 | `l1-worker` (yalnız `CpuL1`'in CPU çözücüsü) |
| `InlineExecutor` | Çağıran | — | Birim testleri |

**Tamamlanma yolu: 5 LDPC işçisi → `l1-ul`.**
- İşçi başına bir SPSC halka vardır; `l1-ul` hepsini yoklar. Çok üreticili kuyruk, kilit ve CAS yoktur.
- İşçi numarası göreve parametre olarak geçer: havuz işi `task(worker)` ile çağırır, iş `complete_one(worker)` der, son çağıran `on_done`'ı kendi halkasına yazar.
- **`execute` hiçbir zaman `false` dönmez:** aynı anda en çok 32 LDPC işi vardır (`kMaxLdpcJobs`, `phy.md` 5.4) ve hepsinin son CB'si aynı işçide bitse bile 64'lük halkaya sığar. `false` tasarım hatasıdır (`fatal`).
- **Notifier bağı:** `execute` işi yazdıktan sonra kurucudaki `Notifier`'ı uyandırır. `l1-ul` döngüsünde `run_pending()` diğer halkalarla birlikte çağrılır (4.2 sırası).
- Bir işçinin işleri sırayla gelir; işçiler arasında sıra yoktur, `on_done` TB'sini kendisi taşır.
- 6 üreticiyle sınandı (3 milyon iş; TSan altında 600 bin): kayıp yok, uyarı yok (ölçüm A.12).

| `false` dönen çağrı | Çağıranın davranışı |
|---|---|
| `WorkerPool::submit` | CPU çözücüsünün `submit`'i de `false` döner; `l1-ul` TB'yi `CrcEntry{tb_ok = false, deadline_hit = true}` ile kapatır (`phy.md` 4.1, 5.4), `pool_reject` artar. `JoinCounter` bırakılır; ayrılmış kaynağı yoktur |
| `SerialExecutor::execute` | `fatal` |

**`WorkerPool`**: sınıf arayüzü, atama ve işçi döngüsü, ölçülen hız ve kuyruk protokolü `phy.md` 5.4'te tanımlıdır; `exec/worker_pool.h` onu aynen gerçekler ve kurucu olarak şunu ekler:

```cpp
static Result<std::unique_ptr<WorkerPool>> create(std::span<const WorkerSpec> workers, std::span<const rt::ThreadSpec> threads,
                                                  const SlotClock& clock);   // workers boşsa: çağıranda çalışır
```

- `WorkerSpec` (CPU, çekirdek türü, sabit frekans) `ThreadPlan`'daki `l1-worker/N` satırlarından kurulur (4.9). Yürütme sırasında işçi numarası = listedeki sırası.
- Havuzun uyku futex'i tektir; yalnızca `submit` uyandırır, uyuyan tüm işçileri tek çağrıyla. Başlamamış iş varken (`pending` > 0) işçi uyumaz, yoklar.
- Metrikler: `ldpc_cycle_ratio{cpu}` (işçinin ölçülen hızı r_i), `ldpc_iter_capped`, `pool_steals{cpu}`, `pool_reject`.

**`stepped` kipte işçisiz havuz.** `workers` boş verilir; ayrı sınıf ve sanal çağrı yoktur, L1 kodu değişmez:

| Çağrı | İşçisiz davranış |
|---|---|
| `submit(tasks)` | İşleri verilen sırayla, dönmeden önce çağıranda, işçi numarası 0 ile çalıştırır; `true` döner |
| `execute(task)` | Aynı |
| `estimate(groups, finish_ns, from_idle)` | Her grubun bitişine `clock.now_ns()` yazar. `stepped` saat çözme sırasında ilerlemediğinden süre hiç aşılmaz: ortak plan (`phy.md` 4.1, 5.4) her TB'yi kabul eder, yineleme sınırı 8 kalır ve sonuç makine hızından bağımsızdır |
| `set_calendar`, `report_ratio` | Yok sayılır |

İşler `JoinCounter` ile `SerialExecutor`'a döner; çağıran `run_pending()` ile sırayı sürdürür. Özyineleme olmaz.

### 4.4 Günlükleme

```cpp
namespace log {
enum class Level  : uint8_t { trace, debug, info, warn, error, fatal };
enum class Module : uint8_t { common, radio, phy, mac, rlc, pdcp, rrc, ngap, gnb, core, count_ };
struct Config {
  std::string path; uint64_t rotate_bytes; uint32_t keep_files; bool console;
  std::array<Level, static_cast<size_t>(Module::count_)> levels;
};
void bind(ConfigNode&, Config&);                           // 4.7'deki `log` bölümü
Result<void> init(const Config&, const rt::ThreadSpec& writer);
void attach_thread(std::string_view name);                 // thread'in halkasını ayırır; rt::Thread çağırır
void set_level(Module, Level) noexcept;
void set_slot(SlotPoint) noexcept;                         // thread_local; sonraki kayıtların slot alanı
void shutdown() noexcept;                                  // halkaları boşaltır, yazar
}  // namespace log
// GSTACK_LOG(phy, warn, "late slot={} margin_us={}", slot, margin);
```

- RT yolu: çağıran thread, kendi SPSC halkasına ikili kayıt yazar `{ticks, site_id, düzey, argümanlar}`; biçimlendirme ve yazma `log` thread'inde yapılır. Kayıt en çok 128 bayttır.
- Argüman türleri: aritmetik, `enum`, `bool`, `std::string_view` (kopyalanır ve kesilir). Başka tür ve 128 baytı aşan sabit boy derleme hatasıdır.
- Biçim dizgesi derleme anında denetlenir (`fmt` 8.1.1, `fmt::format_string`). GCC 11 libstdc++'ta `std::format` yoktur ([GCC11-LIB]).
- Halka doluysa kayıt düşer, `log_dropped{thread}` artar; çağıran beklemez.
- Halkası olmayan thread'in kaydı düşer, `log_dropped{unattached}` artar. Sığmayan metin `...` ile kesilir, denetim karakterleri `\xNN` yazılır.
- **Sıra:** `log::init`, `metrics::start`, `trace::init` bu sırayla ve diğer thread'lerden önce çağrılır; kapanışta önce diğer thread'ler durur, sonra `trace`, `metrics`, `log` kapatılır. `main` kapatmadan dönerse üçü süreç sonunda kendiliğinden kapanır.
- Düzeyler modül başına çalışma anında değişir. `trace` ve `debug` `release` derlemesinde RT modüllerde (`radio`, `phy`, `mac`, `rlc`, `pdcp`, `gnb`) derlenmez: `GSTACK_LOG_RT_DEBUG`, `release` preset'inde `OFF`, diğerlerinde `ON`'dur.
- Argümanla verilen genişlik ve kesinlik (`{:{}}`) derleme anında denetlenemez; `log` thread'i hatalı mesajın yerine ham biçim dizgesini ve hatayı yazar.
- Çıktı: dosya (döner), isteğe bağlı konsol. Biçim: `2026-12-23T11:40:22.123456 [slot 512.7] [PHY] [W] mesaj`; slotu olmayan thread'de `[slot -]`.
- Konsol (stderr) dosyadan sonra ve beklemeden yazılır (`O_NONBLOCK` ile ayrıca açılır, sokette `MSG_DONTWAIT`; paylaşılan stderr'in bayrakları değişmez): okunmayan terminal `log` thread'ini durdurmaz. Ayrıca açılamayan terminale yazılmaz. En çok 256 KiB bekler; sığmayan satır konsola yazılmaz, sayısı bildirilir.
- Mesajlar İngilizce, tek satır, `anahtar=değer` alanlıdır.

### 4.5 Metrikler

```cpp
namespace metrics {
class Counter   { public: void add(uint64_t n = 1) noexcept; uint64_t value() const noexcept; };   // value: thread'lerin toplamı
class Gauge     { public: void set(double) noexcept; double value() const noexcept; };
class Histogram {                                                   // 64 log2 kovası
 public:
  struct Snapshot { std::array<uint64_t, 64> buckets; uint64_t count, sum, max; };
  void record(uint64_t) noexcept;
  Snapshot snapshot() const noexcept;
};
Counter&   counter(std::string_view name, std::string_view label = {});     // yalnız açılışta; aynı (ad, etiket) aynı nesne
Gauge&     gauge(std::string_view name, std::string_view label = {});
Histogram& histogram(std::string_view name, std::string_view label = {});
struct Config { std::string jsonl_path, socket_path; uint32_t period_ms; };
void bind(ConfigNode&, Config&);                                            // 4.7'deki `metrics` bölümü
Result<void> start(const Config&, const rt::ThreadSpec& collector);         // iki yol da boşsa thread açılmaz
void shutdown() noexcept;                                                   // son satırı yazar
}  // namespace metrics
```

- Yazma: `rt::thread_index()` ile seçilen, thread'e özel önbellek satırında `relaxed` atomik; kilit yoktur. `Gauge` tek değerdir, son yazan kalır.
- Nesneler açılışta alınır ve başvuru olarak saklanır; RT yolunda ada göre arama yapılmaz.
- `metrics` thread'i 1 s'de bir toplar; JSON Lines dosyasına ve yerel Unix soketine yazar. Test betikleri aynı dosyayı okur. Satırın düzeni `metrics.h`'dedir.
- `value()` ve `snapshot()` toplayıcı ve testler içindir. Toplam ve en büyük değer kovaların yanında tutulur: log2 kovası, 7.2'deki süre sınırlarını tek başına ayıramaz.
- Zorunlu metrikler:

| Alan | Metrikler |
|---|---|
| Radyo | `slot_lost_tx`, `tx_host_late`, `tx_late`, `tx_underflow`, `tx_seq_error`, `rx_overflow`, `rx_seq_error`, `lost_samples`, `radio_state`, `ref_unlocked`, `lo_unlocked` |
| Slot | `dl_slot_missed`, `ind_tx_dropped`, `sched_late` (L1'e teslim sınırı aşıldı, 2.6), `tick_latency_us`, `stage_us{stage}` (2.6'daki her adım), `ul_due_margin_us` (sonuç ile `pusch_due` arası; geç sonuçta 0), `ul_due_missed` (`pusch_due`'dan sonra yazılan sonuç), `deadline_hit` |
| L1 (`CpuL1`), DL | `dl_start_late` (`l1-dl` slota T(n) − 270 µs'den sonra başladı, slot kodlanmadı), `tx_slot_dropped` (`tx_slot` dolu ya da slotun örnek yeri hâlâ okunuyor, slot kodlanmadı), `ind_dl_dropped` (`ind_dl`'de `Control`'ün yeri dışında yer yok, `Error` düştü), `tx_clipped` (`cs16`'ya doyurulan örnek) |
| L1 (`CpuL1`), UL | `ul_grid_empty` (`grid_free` boş, istek `Late` oldu), `ind_rx_dropped` (`ind_rx` dolu; düşen `Rach` ve `Error`), `ul_soft_buffer_exhausted` (yumuşak tampon kalmadı, TB çözülmedi) |
| LDPC | `ldpc_iter_capped`, `ldpc_cycle_ratio{cpu}`, `pool_steals{cpu}`, `pool_reject` |
| Thread | `wake_latency_us{thread}`, `rt_load{cpu}` (100 ms penceresinin en büyüğü, 2.4), `queue_depth_max{queue}`, `pool_exhausted`, `log_dropped` |
| Makine | `pkg_temp_c`, `freq_mhz{cpu}`, `throttle_count`, `rss_bytes` |
| GPU (`CudaL1`) | `gpu_graph_us{graph}`, `gpu_detect_us`, `gpu_launch_us`, `gpu_instance_busy` (boş çizge örneği bulunamayan slot sayısı), `ldpc_cycle_ratio{gpu}`, `oc_event_count`, `vdd_in_w`, `gpu_temp_c` (`orin-nx.md`) |

### 4.6 İzleme

```cpp
namespace trace {
enum class Phase : uint8_t { begin, end, instant };
struct EventId { uint16_t v; };
struct Config { std::string dir; uint32_t ring_mib, dump_ms, min_dump_interval_s; };   // 16, 200, 10
void bind(ConfigNode&, Config&);                           // 4.7'deki `trace` bölümü
Result<void> init(const Config&, const rt::ThreadSpec& writer);   // dir boşsa izleme kapalıdır
void shutdown() noexcept;                                  // önceki tetikleri işler, thread'i bitirir
EventId event(std::string_view name);                      // yalnız açılışta
void emit(EventId, Phase, uint32_t slot, uint32_t arg = 0) noexcept;
void trigger(const char* reason) noexcept;                 // bayrak koyar; dökümü trace thread'i yapar. Sinyal işleyicisinden çağrılabilir
bool dump_and_wait(const char* reason, int64_t timeout_ns) noexcept;   // en kısa aralığa bakmaz, dökümün bitmesini bekler; ölümcül hata içindir (4.8)
class Scope {                                              // begin / end çifti
 public:
  Scope(EventId, uint32_t slot) noexcept;
  ~Scope();
};
}  // namespace trace
```

- Thread başına ikili halka: `{ticks, event_id, begin|end|instant, slot, arg}`; 16 MB, üzerine yazar. `slot`: `slot_index` (4.10).
- Tetik: `dl_slot_missed`, `slot_lost_tx`, `deadline_hit` veya sinyal; 10 s'de en çok bir döküm. Son 200 ms dosyaya dökülür. `scripts/dev/trace2perfetto.py` bunu Perfetto/Chrome JSON biçimine çevirir.
- Kapalıyken maliyet tek dal; açıkken olay başına hedef ≤ 20 ns.

### 4.7 Yapılandırma

```cpp
template <class T> concept ConfigNumber = std::is_arithmetic_v<T> && !std::is_same_v<T, bool>;
template <class T> concept ConfigScalar = ConfigNumber<T> || std::is_same_v<T, bool> || std::is_same_v<T, std::string>;
template <ConfigNumber T> struct Range {                                       // iki uç dahil; yalnızca sayısal türlerde
  T min = std::numeric_limits<T>::lowest(), max = std::numeric_limits<T>::max();
};
struct ConfigEntry { std::string path, value; bool from_file; };                // false: varsayılan; gizli anahtarda value = "***"
class ConfigNode {
 public:
  static Result<ConfigNode> load(const std::string& path);
  ConfigNode child(std::string_view key);                                      // yoksa boş düğüm; hata alttaki required'da
  bool has(std::string_view key) const;                                        // anahtar dosyada var mı; kayıt ve hata üretmez
  std::vector<ConfigNode> items();                                             // dizi elemanları, sırayla; anahtar yoksa hatasız boş, dizi değilse hata
  // T: sayı, bool, std::string. Aralık yalnızca sayıda verilebilir
  template <ConfigScalar T> void required(std::string_view key, T& out);
  template <ConfigNumber T> void required(std::string_view key, T& out, std::type_identity_t<Range<T>>);
  template <ConfigScalar T> void optional(std::string_view key, T& out);       // out'taki değer varsayılandır
  template <ConfigNumber T> void optional(std::string_view key, T& out, std::type_identity_t<Range<T>>);
  template <ConfigScalar T> void value(T& out);                                // düğümün kendisi; items() elemanı için
  template <ConfigNumber T> void value(T& out, std::type_identity_t<Range<T>>);
  template <class E> void choice(std::string_view key, E& out, std::initializer_list<std::pair<std::string_view, E>>);   // anahtar yoksa out'taki varsayılan kalır
  void fail(std::string_view reason);                                          // tür ve aralıkla anlatılamayan kural (ör. iki anahtar arası); düğümün ilk hatası tutulur
  Result<void> finish();                                                       // yalnız kökte: tüm hatalar + okunmamış anahtarlar
  // Etkin yapılandırma (C3 ekler)
  void secret(std::string_view key);                                           // okunmadan önce çağrılır; değer kayda ve hata iletisine girmez
  std::vector<ConfigEntry> effective() const;                                  // yalnız kökte, finish() başarılıysa: okunan her anahtar, okunma sırasıyla
};
// Her modül: void bind(ConfigNode&, ModulConfig&);
```

- Biçim: YAML, `yaml-cpp` 0.7.0. Dosyalar `configs/` altındadır.
- Diziler `items()` ile okunur: `for (auto& n : c.child("cpus").items()) { uint32_t cpu = 0; n.value(cpu, {0, 63}); set.set(cpu); }`. `share_priority` gibi iç içe dizide iki kez `items()` çağrılır.
- `uint8_t` ve `int8_t` sayı olarak okunur (yaml-cpp bunları karakter sayar; dönüşüm geniş türde yapılır). Hatalı düğümde `out` değişmez.
- Sayı ve bool biçimi katıdır; şunlar reddedilir: tırnaklı sayı (`"30"`), baştaki sıfır (`010`), `true` ve `false` dışındaki bool (`yes`, `on`, `True`, tırnaklı olanlar). `0x` ile on altılık tam sayı kabul edilir.
- Dosya başına en çok 10 000 değer kabul edilir; takma ad (`*ad`), gösterdiği değerlerin tamamı yazılmış gibi sayılır. Aşan dosya reddedilir: iç içe birkaç takma ad, milyarlarca değere açılabilir.
- Şema C++'tadır: her modül kendi `struct`'ını ve `bind` işlevini verir. Tür, aralık ve zorunluluk denetlenir; hatalar toplanır ve `finish()` hepsini `dosya:satır: anahtar.yolu: neden` biçiminde döner. Bilinmeyen anahtar hatadır.
- Birim anahtar adındadır: `tx_gain_db`, `t300_ms`. Frekans alanları `phy.md` 1.3'ün adlarını taşır.

gNB dosyasının üst düzey anahtarları (`configs/gnb/n78_20mhz.yaml`):

```yaml
host_plan: configs/host/i7-1355u.yaml   # 4.9; zorunlu
realtime: strict                        # strict | relaxed | off
l1_backend: cpu                         # cpu | cuda
ldpc_backend: avx2                      # avx2 | neon; verilmezse mimariye göre; yalnız l1_backend: cpu iken
radio:
  config: configs/radio/b206mini.yaml   # sürücü, kazanç, tel biçimi, kalibrasyon
  time: realtime                        # realtime | stepped (3.3)
cell:
  band: 78
  scs_khz: 30
  bandwidth_mhz: 20
  dl_carrier_center_arfcn: 632628       # 3489,42 MHz; TDD'de UL aynı
  gscn: 7839                            # ssb_arfcn = 632640 (hesap: 600000 + 96·(GSCN − 7499))
  coreset0_index: 12                    # 20 MHz'te 11, 12; 40 MHz'te 10, 11, 12 geçerli
```

Günlük, metrik ve izleme bölümleri gNB ve çekirdek dosyalarında aynıdır; hepsi isteğe bağlıdır, değerler varsayılanlardır. Boş yol o çıktıyı kapatır:

```yaml
log:
  path: ""                              # dosya; path.1 en yeni eski dosyadır
  console: true                         # stderr
  rotate_mib: 64                        # 0: dosya döndürülmez
  keep_files: 8
  level: info                           # trace | debug | info | warn | error | fatal
  levels: {}                            # modüle özel düzey, ör. { phy: debug, core: warn }
metrics: { jsonl_path: "", socket_path: "", period_ms: 1000 }
trace: { dir: "", ring_mib: 16, dump_ms: 200, min_dump_interval_s: 10 }
```

| Anahtar | Değer | Etki |
|---|---|---|
| `host_plan` | dosya yolu | Thread planı ve sistem ayarları (4.9). gNB ve çekirdek aynı dosyayı gösterir |
| `realtime` | `strict` | 2.8 denetiminde eksik varsa süreç başlamaz |
| | `relaxed` | Eksikler `warn` olarak yazılır, süreç başlar |
| | `off` | Gerçek zaman düzeninin tamamı kapanır (4.9): öncelik, CPU maskesi, plan ve makine denetimi. `radio.time: stepped` bunu gerektirir; CI bu kiple koşar |
| `l1_backend` | `cpu` | `CpuL1`: AVX2 veya NEON (`phy.md` 6.5) |
| | `cuda` | `CudaL1`: L1'in tamamı GPU'da (`orin-nx.md`) |
| `ldpc_backend` | `avx2`, `neon` | `CpuL1` içindeki LDPC çözücüsü (`phy.md` 4.1). Mimariye uymayan değer veya `l1_backend: cuda` ile birlikte verilmesi hatadır |
| `ngap.local_address` | IPv4 | N2'nin yerel adresi, tek arayüz; zorunlu. 0.0.0.0 reddedilir (`ran-protocols.md` 7.1) |
| `ngap.amf_address` | IPv4 | AMF'nin N2 adresi (çekirdekte `n2.address`); zorunlu. 0.0.0.0 reddedilir |

`rrc/cell`'in okuduğu anahtarlar (yukarıdaki iki N2 adresi dışında):

| Anahtar | Değer | Varsayılan |
|---|---|---|
| `cell.band`, `cell.scs_khz` | 78; 30 | zorunlu |
| `cell.bandwidth_mhz` | 20, 40 | zorunlu |
| `cell.dl_carrier_center_arfcn` | çift; 20 MHz 620668–652666, 40 MHz 621334–652000 | zorunlu |
| `cell.gscn`, `cell.coreset0_index` | 7711–8051; 10–12 | `phy.md` 1.3 seçim kuralı |
| `cell.phys_cell_id` | 0–1007 | zorunlu |
| `cell.plmn.mcc`, `.mnc` | 3; 2 veya 3 hane, metin | zorunlu |
| `cell.tac` | 1–0xFFFFFF, 0xFFFFFE hariç | zorunlu |
| `cell.cell_id` | 0 … 2^(36 − `gnb_id_bits`) − 1; NR Cell Identity = `gnb_id` ‖ `cell_id` | zorunlu |
| `cell.slices[]` | en çok 8; `sst` 0–255, `sd` 24 bit (0xFFFFFF: yok) | `[{sst: 1}]` |
| `cell.max_ue` | 1–32 | 32 |
| `cell.prach_root_sequence_index` | 0–137 | 1 |
| `cell.tx_power_dbm` | −30…60; antendeki toplam ortalama güç | zorunlu |
| `cell.dl_rms_dbfs` | −44…−6; kartın aldığı örneklerin ortalama düzeyi, 0 dBFS = 32768² (`phy.md` 2.5) | −14 |
| `cell.preamble_target_power_dbm` | −202…−60, çift | −104 |
| `cell.p0_nominal_pusch_dbm`, `cell.p0_nominal_pucch_dbm` | −202…24, çift | −96, −100 |
| `cell.q_rx_lev_min_dbm` | −140…−44, çift | −130 |
| `cell.default_paging_cycle_frames` | 32, 64, 128, 256 | 128 |
| `cell.ims_emergency_support` | bool | false |
| `cell.sib2.enabled`, `.period_frames`, `.window_slots` | bool; 8…512 (2'nin katları); 5·2ⁿ, 5…1280, periyottan uzun olamaz | false, 32, 20 |
| `cell.ul_max_cb_per_slot` | 1–255 | 14 |
| `mac.ul_proactive_grant`, `mac.rlf_dtx_count` | bool; 1–10000 | true, 100 |
| `mac.pf_time_constant_ms`, `mac.olla_step_db`, `mac.olla_target_bler` | 1–10000; 0,01–3; 0,001–0,5 | 100; 0,5; 0,1 |
| `rrc.inactivity_timer_ms`, `rrc.procedure_guard_ms`, `rrc.gbr_load_limit` | 1000–3 600 000; 100–10000; 0–1 | 10000; 1000; 0,7 |
| `security.ciphering_order`, `security.integrity_order` | NEA0–2; NIA0–2 (NIA0 yalnız testte), yinelenmez | `[NEA2, NEA1, NEA0]`, `[NIA2, NIA1]` |
| `ngap.amf_port`, `ngap.gnb_id_bits` | 1–65535; 22–32 | 38412; 22 |
| `ngap.gnb_id` | `gnb_id_bits` bit | zorunlu |
| `ngap.ran_node_name` | PrintableString, 1–150 | `gstack-gnb` |
| `n3.address` | IPv4; 0.0.0.0 reddedilir | 127.0.0.2 |

- `cell.dl_rms_dbfs` aralığı (hesap): sınırların dışında örneklerin kendisi, 256QAM'in %3,5'lik EVM sınırını (`phy.md` 2.5) tüketir. Üstte I ve Q'nun kırpılması, Gauss dağılımlı sinyalde EVM² = 2·((1 + a²)·Q(a) − a·φ(a)), a = √2·10^(−L/20): L = −6'da %2,8, −5,6'da %3,5. Altta DAC'ın 12 biti ([B206]), EVM² = 2·(2⁻¹¹)²/12 / 10^(L/10): −44'te %3,2, −44,9'da %3,5.
- İstenen arka uç derlenmemişse (`l1_backend: cuda` için `GSTACK_ENABLE_CUDA=ON` gerekir) süreç başlamaz.
- Türetilen alanlar (`ssb_arfcn`, `dl_point_a_arfcn`, `offsetToPointA`, k_SSB) dosyada verilmez; `phy.md` 1.3 kuralıyla hesaplanır. Geçersiz üçlü başlatmayı durdurur.
- **Etkin yapılandırma** varsayılanlarıyla birlikte günlüğe yazılır. `ConfigNode`, `required`, `optional`, `value` ve `choice` çağrılarının `out`'ta bıraktığı değeri kaydeder; modüller ikinci bir anahtar listesi yazmaz. Süreç, `finish()` ve `log::init`'ten sonra bir kez çağırır:

  ```cpp
  // src/common/log/config_log.h (C3)
  void log_config(std::string_view file, std::span<const ConfigEntry>);   // info; anahtar başına bir satır: "config <dosya> key=<yol> value=<değer> source=file|default"
  ```

  Gizli değer taşıyan anahtar `secret()` ile işaretlenir ve `***` olarak yazılır. `secret()` altındaki bütün anahtarları gizler; `fail()` yalnız kendi düğümünün değerini gizler, modül gizli değeri iletiye koymaz. Dosya yolu gizli sayılmaz (`db.key_file`): anahtarın kendisi yapılandırmada durmaz (`core-network.md` 5).
- Çalışma anında yeniden yükleme yoktur; değişiklik yeniden başlatma ister.

### 4.8 Hata işleme

| Sınıf | Yöntem |
|---|---|
| Beklenen başarısızlık (yapılandırma, bozuk PDU, kaynak yok) | `Result<T>` veya durum enum'u; `[[nodiscard]]` |
| Başlatma hatası | `Result` yukarı taşınır; `main` mesajı yazar, sıfırdan farklı kodla çıkar |
| Programlama hatası | `GSTACK_ASSERT` her derlemede açıktır. Ölümcül hatada sıra: stderr, günlük (en çok 2 s), iz dökümü (en çok 3 s), `abort` |
| Ağdan gelen veri | Hiçbir zaman assert ile denetlenmez; `Result` ile reddedilir ve sayılır |
| Dış kütüphane istisnası | Kütüphane sınırındaki tek dosyada yakalanır, `Error`'a çevrilir |
| RT yolunda hata | Slot veya UE düzeyinde yalıtılır; süreç durmaz, sayaç + olay |

`Result<T>` GCC 11'de `<expected>` bulunmadığı için (ölçüm A.7) bizimdir; bildirimi Bölüm 4'ün başındadır.

### 4.9 Thread'ler ve thread planı

```cpp
namespace rt {
using CpuSet = std::bitset<64>;
enum class SchedPolicy : uint8_t { other, fifo };
struct ThreadSpec {
  std::string name;                                      // en çok 15 karakter
  CpuSet cpus;                                           // boş: maske uygulanmaz
  SchedPolicy policy = SchedPolicy::other;
  int priority = 0;                                      // fifo: 1–99, other: 0
  int nice = 0;                                          // yalnız other
  uint32_t stack_kib = 1024;                             // YAML'da verilmezse bu
  uint32_t spin_us = 5;                                  // Notifier yoklaması
  bool external = false;                                 // dış kütüphanenin açtığı thread'ler (UHD); sayısı bizde değil
};
struct CoreClassSpec { CpuSet cpus; uint32_t khz; };     // sabit frekans
struct PowerSpec { int nvpmodel = -1; uint32_t gpu_mhz = 0; };   // Jetson güç kipi ve beklenen GPU saati; −1: anahtar yok
struct ThreadPlan {
  std::string arch;                                      // x86_64 | aarch64
  CpuSet isolated, housekeeping;
  CoreClassSpec p, e;                                    // tek tür çekirdekli makinede yalnız p
  std::vector<ThreadSpec> threads;
  std::vector<std::vector<std::string>> share_priority;  // aynı CPU'da bilerek eşit öncelikli gruplar
  std::string boot, preempt;                             // boot: grub | extlinux
  CpuSet nohz_full, rcu_nocbs, irq_affinity, pm_qos_cpus;
  uint32_t pm_qos_resume_latency_us;
  uint8_t xhci_irq_cpu;
  PowerSpec power;                                       // yalnız Jetson (orin-nx.md 1.4)
  PageSize page_size;                                    // MappedRegion (4.1)
  std::optional<ThreadSpec> fallback;                    // yalnız off: planda olmayan ad için find()'ın döndürdüğü
  const ThreadSpec* find(std::string_view name) const noexcept;   // strict, relaxed: yoksa nullptr
};
inline constexpr size_t kMaxThreads = 32;
uint8_t thread_index() noexcept;                         // metrik yuvası: çalışan rt::Thread'lerde 1…31, tekil; diğer thread'lerin (main, UHD) ortak yuvası 0
enum class Realtime : uint8_t { strict, relaxed, off };   // 4.7'deki realtime anahtarı
enum class L1Backend : uint8_t { none, cpu, cuda };       // planda hangi adların aranacağı; none: L1'siz süreç (gstack-core)
struct Machine { std::string arch; uint32_t cpus; static Machine current(); };   // uname -m, çevrimiçi CPU sayısı
// strict, relaxed: plan denetlenir. off: denetlenmez; her ThreadSpec other, öncelik 0, nice 0, boş maske olur
Result<ThreadPlan> load_plan(const std::string& path, Realtime, L1Backend = L1Backend::none);
Result<ThreadPlan> load_plan(const std::string& path, Realtime, L1Backend, const Machine&);   // başka makinenin planı (test)
class Thread {                                           // move-only; yıkıcı durdurur ve bekler
 public:
  using Entry = void (*)(void* ctx, const std::atomic<bool>& stop) noexcept;
  Thread(Thread&&) noexcept;
  Thread& operator=(Thread&&) noexcept;
  ~Thread();
  static Result<Thread> start(const ThreadSpec&, Entry, void* ctx);
  void request_stop() noexcept;                          // Notifier'da uyuyanı çağıran ayrıca uyandırır
  void join() noexcept;
};
using StartHook = void (*)(std::string_view thread_name);
void add_start_hook(StartHook) noexcept;                 // en çok 4; ilk thread'den önce
class RtScope { public: RtScope() noexcept; };           // rt/guard.h, 8.2: blok boyunca rt_guard denetler
class RtExemption { public: RtExemption() noexcept; };   // 8.2'nin izin verdiği çağrı çevresinde denetimi askıya alır

// rt/host_check.h
struct HostDeviation { std::string setting, expected, actual; };
std::vector<HostDeviation> find_deviations(const ThreadPlan&, std::span<const std::string_view> own_threads = {}, const std::string& root = {});
Result<std::vector<std::string>> check_host(ThreadPlan&, Realtime, std::span<const std::string_view> own_threads = {}, const std::string& root = {});
Result<std::string> lock_memory(Realtime);               // mlockall; relaxed'ta başarısızlık değer olarak döner (uyarı metni)
}  // namespace rt
```

- `start`: politika, öncelik ve maske `pthread_attr_t` ile, `PTHREAD_EXPLICIT_SCHED` kullanılarak oluşturma anında verilir; thread hiçbir an başka CPU'da veya önceliksiz koşmaz. `nice` her OTHER thread'inde plandaki değere getirilir, 0 dahil: yeni thread, yaratanın değerini devralır. Yığına önceden dokunulur, ad `pthread_setname_np` ile yazılır. Yetki yoksa veya maskedeki bir CPU yoksa `Error` döner, sessizce OTHER'a düşülmez.
- **Başlangıç kancası:** `add_start_hook` ile kaydedilen işlevler her `rt::Thread`'de, girişten önce, adı, numarası, önceliği ve CPU'su kesinleşmiş olarak çağrılır; `start` onlar bitince döner. Bellek ayırabilirler (`RtScope` dışındadırlar). `log::attach_thread` (4.4) ve izleme halkası (4.6) buna bağlanır.
- FIFO thread'in girişi `RtScope` içinde koşar; `external: true` olanınki değil, çünkü o giriş yalnızca dış kütüphaneyi çağırır.
- **Süreç açılışı:** `load_plan` → `check_host` → `lock_memory` → havuzlar → thread'ler. `check_host`, `rt.sh check` ile aynı ayarları denetler (2.8). `own_threads`, sürecin kendi başlattığı thread'lerin adlarıdır; `RLIMIT_RTPRIO` ve `RLIMIT_NICE` yalnızca onlara göre aranır (boşsa planın tamamı).
- Plan makine başına bir dosyadır: `configs/host/i7-1355u.yaml`, `orin-nx.yaml` (`CudaL1`), `orin-nx-cpu.yaml` (`CpuL1`, yedek). Hangisinin yükleneceği `host_plan` anahtarıyla verilir; tahmin edilmez. L1 işçi sayısı, CPU'lar, öncelikler ve sabit frekanslar yalnızca buradan gelir. Bu dosya 2.4 ve 2.8 tablolarının tek kaynağıdır; `rt.sh` aynı dosyayı `python3-yaml` ile okur. i7-1355U dosyasının tamamı:

```yaml
arch: x86_64
page_size: 2m
cpus:
  isolated: [0, 1, 2, 3, 4, 5, 6, 7, 10, 11]
  housekeeping: [8, 9]
  p: { cpus: [0, 1, 2, 3], freq_khz: 2100000 }
  e: { cpus: [4, 5, 6, 7, 8, 9, 10, 11], freq_khz: 1500000 }
kernel:                                  # önyükleme parametreleri; isolcpus = cpus.isolated
  boot: grub                             # grub | extlinux
  nohz_full: [1, 2, 3, 4, 5, 6, 7, 10, 11]
  rcu_nocbs: [0, 1, 2, 3, 4, 5, 6, 7, 10, 11]
  irq_affinity: [8, 9]
  preempt: full
irq: { xhci_cpu: 4 }
cstate: { cpus: [0, 2, 4, 5, 6, 7, 10, 11], pm_qos_resume_latency_us: 1 }
share_priority:
  - [ran-slot, l1-dl]
threads:
  - { name: usb-evt, cpus: [4], policy: fifo, priority: 95, external: true }
  - { name: radio-evt, cpus: [4], policy: fifo, priority: 94 }
  - { name: radio-rx, cpus: [5], policy: fifo, priority: 90 }
  - { name: radio-tx, cpus: [5], policy: fifo, priority: 88 }
  - { name: ran-slot, cpus: [2], policy: fifo, priority: 80, spin_us: 0 }
  - { name: l1-dl, cpus: [2], policy: fifo, priority: 80, spin_us: 0 }
  - { name: l1-rx, cpus: [6], policy: fifo, priority: 75 }
  - { name: l1-ul, cpus: [0], policy: fifo, priority: 70 }
  - { name: l1-worker/0, cpus: [0], policy: fifo, priority: 60 }
  - { name: l1-worker/1, cpus: [6], policy: fifo, priority: 60 }
  - { name: l1-worker/2, cpus: [7], policy: fifo, priority: 60 }
  - { name: l1-worker/3, cpus: [10], policy: fifo, priority: 60 }
  - { name: l1-worker/4, cpus: [11], policy: fifo, priority: 60 }
  - { name: ran-up, cpus: [7], policy: fifo, priority: 50 }
  - { name: core-upf, cpus: [9], policy: fifo, priority: 10 }
  - { name: uhd-log, cpus: [8], policy: fifo, priority: 1, external: true }
  - { name: ran-cp, cpus: [8, 9], policy: other, nice: -10 }
  - { name: core-ctrl, cpus: [8, 9], policy: other, nice: -10 }
  - { name: log, cpus: [8, 9], policy: other }
  - { name: metrics, cpus: [8, 9], policy: other }
  - { name: trace, cpus: [8, 9], policy: other }
```

Jetson planlarında ayrıca `power` anahtarı vardır (`orin-nx.md` 1.4); x86 planında bulunursa hatadır. `rt.sh` kipi uygular, `rt.sh check` ve süreç denetler; CPU saati `cpus.p.freq_khz`'tir:

```yaml
power: { nvpmodel: 4, gpu_mhz: 1173 }    # 40 W taşıyıcısı; NVIDIA geliştirme kiti taşıyıcısında { nvpmodel: 0, gpu_mhz: 918 }
```

`realtime` kipine göre (4.7):

| | `strict` | `relaxed` | `off` |
|---|---|---|---|
| Plan denetimi (aşağıdaki tablo, `arch` ve CPU sayısı dahil) | Hata | Hata | Yapılmaz |
| Makine denetimi (2.8, `host_check`) | Hata | `warn` | Yapılmaz |
| Politika, öncelik, nice | Plandan | Plandan | OTHER, 0 |
| CPU maskesi | Plandan | Plandan | Uygulanmaz |
| `mlockall` | Zorunlu | Denenir | Çağrılmaz |
| `spin_us` | Plandan | Plandan | 0 |

- **`relaxed`'ta nice:** `RLIMIT_NICE` negatif değere izin vermiyorsa `check_host` bunu sapma olarak bildirir ve planın kopyasındaki değeri izin verilen en düşüğe yükseltir; yoksa `start` hata döner ve süreç başlayamazdı. FIFO önceliği hiçbir kipte değiştirilmez.
- `nice(1)` ile başlatılmış süreçte 0'a dönmek yetki ister; `off` kipinde thread'ler o zaman sürecin değeriyle koşar.
- `off`: aynı plan dosyası, planda yazan CPU'ları bulunmayan makinede de yüklenir (ör. 4 vCPU'lu CI). Yalnızca YAML biçimi ve thread adları okunur; planda bulunmayan ad varsayılan `ThreadSpec` alır (`fallback`, adı `unplanned`). Bu yüzden thread sayan kod `find()` ile değil `threads` üzerinden sayar.
- Kipi yalnızca `load_plan` bilir; `rt::Thread` kendisine verilen `ThreadSpec`'i uygular.

Plan denetleyicisi şunları arar:

| Kural | Ayrıntı |
|---|---|
| Makine | `arch` ve CPU sayısı çalışılan makineyle aynıdır |
| Yer | F thread'i tek CPU'dadır; `core-upf` ve `uhd-log` dışındakiler yalıtılmış CPU'dadır. OTHER thread'i yalnızca `housekeeping` CPU'larındadır |
| C-state | F thread'i bulunan her yalıtılmış CPU `cstate.cpus` listesindedir; yoksa CPU derin uykuya iner ve kabul ölçümü onu yargılamaz (2.7) |
| Adlar | Seçilen arka ucun istediği her ad tam bir kez vardır. `l1_backend: cuda` iken `l1-rx` ve `l1-worker/*` istenmez (`orin-nx.md` 6.1) |
| **Eşit öncelik** | Aynı CPU'da iki F thread'i eşit öncelikte olamaz. **Tek istisna `share_priority`:** listedeki grubun üyeleri aynı CPU'da ve aynı öncelikte olmak, hepsi `spin_us: 0` taşımak zorundadır; grup dışı eşitlik yine hatadır |
| `external` | Birden çok thread'i temsil eder (`usb-evt`: libusb olay ve UHD eşzamansız mesaj; `uhd-log`: iki günlük thread'i). Kendi içlerindeki eşitlik denetlenmez: ikisi de uyuyarak bekler. Başka bir thread ile eşitlik hatadır |
| Yoklama | `spin_us` ≤ 5 |

- gNB ve çekirdek ayrı süreçlerdir, aynı dosyayı okur ve yalnızca kendi thread'lerini başlatır.

### 4.10 Zaman (`src/common/time`)

`SampleTime`, `SlotPoint` ve `SlotClock`'un tek tanımı buradadır; `phy.md` 6.3 ve `src/radio` bu başlıkları kullanır.

```cpp
using SampleTime = int64_t;                                // SFN 0 / slot 0'ın ilk DL örneğinden beri (2.5)

struct SlotPoint {                                         // μ = 1
  uint16_t hsfn, sfn; uint8_t slot;                        // 0–1023, 0–1023, 0–19
  friend constexpr bool operator==(const SlotPoint&, const SlotPoint&) = default;
};
inline constexpr int64_t kSlotsPerFrame = 20, kFrames = 1024, kHyperFrames = 1024;
inline constexpr int64_t kSlotPointPeriod = kSlotsPerFrame * kFrames * kHyperFrames;   // SlotPoint'in sarma boyu
constexpr SlotPoint slot_point(int64_t slot_count) noexcept;               // sarmayan sayaçtan; negatifte de doğru
constexpr uint32_t  slot_index(SlotPoint) noexcept;                        // 0 … kSlotPointPeriod − 1
constexpr SlotPoint operator+(SlotPoint, int32_t slots) noexcept;          // sarmalı
constexpr int32_t   slot_distance(SlotPoint to, SlotPoint from) noexcept;  // işaretli en kısa uzaklık; tam yarıda −kSlotPointPeriod / 2
constexpr SampleTime slot_start_sample(int64_t slot_count, uint32_t slot_samples) noexcept;
constexpr int64_t    slot_count_at(SampleTime, uint32_t slot_samples) noexcept;   // örneği içeren slot; negatifte de aşağı yuvarlar

class SampleRatio {                                        // örnek ↔ ns, tam oranla; iki yön de aşağı yuvarlar
 public:
  explicit SampleRatio(uint32_t sample_rate_hz) noexcept;
  int64_t    to_ns(SampleTime samples) const noexcept;
  SampleTime to_samples(int64_t ns) const noexcept;
};
class OffsetFilter {                                       // son 1 s'nin en küçük farkı; 125 ms'lik 8 dilim
 public:
  OffsetFilter() noexcept;
  int64_t add(int64_t now_ns, int64_t offset_ns) noexcept;   // now_ns ≥ 0 ve azalmaz
};

class SlotClock {                                          // yazan: yalnız radio-rx; okuyan: her thread, kilitsiz
 public:
  enum class Mode : uint8_t { realtime, stepped };
  SlotClock(Mode, uint32_t sample_rate_hz, uint32_t slot_samples,   // slot_samples tam 500 µs olmalıdır
            int64_t delivery_delay_ns) noexcept;           // ≥ 0; radyo yapılandırmasından; stepped yok sayar
  void observe(SampleTime end) noexcept;                   // end'den önceki örnekler alındı
  int64_t    now_ns() const noexcept;                      // realtime: CLOCK_MONOTONIC; stepped: son observe'un zamanı
  SampleTime sample_now() const noexcept;                  // havadaki örnek; stepped: son observe'un sonu
  int64_t    mono_at(SampleTime) const noexcept;           // o örneğin havadaki anı, now_ns ekseninde
  int64_t    slot_start_ns(int64_t slot_count) const noexcept;
};

class TimerWheel {                                         // tek thread; bellek kurucuda ayrılır
 public:
  using Callback = void (*)(void* ctx, uint32_t arg) noexcept;
  struct Handle { uint32_t index = 0, generation = 0; };   // generation 0: geçersiz
  TimerWheel(uint32_t max_timers, int64_t tick_ns, int64_t start_ns);   // kopyalanmaz, taşınmaz
  [[nodiscard]] Handle start(int64_t delay_ns, Callback, void* ctx, uint32_t arg) noexcept;   // son advance()'ten sayılır; geçersiz Handle: yer yok
  bool cancel(Handle) noexcept;                            // false: bitmiş veya geçersiz
  void advance(int64_t now_ns) noexcept;                   // süresi dolanları bitiş sırasıyla çağırır
  int64_t next_expiry_ns() const noexcept;                 // timerfd kuran thread için; yoksa INT64_MAX. Karmaşıklık aşağıda
};
```

- `hsfn` 10 bittir ([331] 6.2.2, `hyperSFN-r17`).
- `SlotClock`: `CLOCK_MONOTONIC` − (örnek zamanı / fs) farkının 1 s'lik penceredeki en küçüğünü (`OffsetFilter`) alır, `delivery_delay_ns`'i düşer ve tek atomik değerde yayımlar. Saat kaynağı `tsc`'dir (ölçüm A.1). Aygıt saati konaktan yavaşsa süzgeç en çok 1 s · frekans farkı kadar erken gösterir (10 ppm'de 10 µs, hesap); bu, yayın kesimini erkene alır.
- **İlk `observe`'dan önce** `realtime` saati örnek 0'ı kurucunun çağrıldığı an sayar; bu değer hiçbir süre sınırında kullanılmaz (3.5). `stepped` saati 0'dan başlar.
- **`delivery_delay_ns`:** bir paketin son örneğinin havadaki anından `observe`'a kadar geçen en kısa süre (D_rx). Düşülmezse `mono_at` havadaki andan D_rx kadar geç bir an verir ve yayın kesimi o kadar gecikir (2.6). Fazla düşmek kesimi erkene alır, az düşmek geciktirir. Anahtar `configs/radio/` altında, `fs` başınadır; `src/gnb` okur ve kurucuya verir. Varsayılan: `uhd` için 27 000 ns (hesap: 7696 B / 400 MB/s = 19,2 µs + `radio-rx` uyanması 3 µs + dönüştürme 5 µs, 2.6; `usb-evt` uyanması katılmadığından alt sınırdır), `loopback` ve `file` için 0. Adımlı kipte 0'dır.
- **`delivery_delay_ns` ölçümü** (`gstack-radio-probe`; 3.4'ün TRX → 40 dB → RX2 düzeneği; hücrenin `fs`'i, tel biçimi, paketi ve thread planıyla; önce `tx_rx_offset_samples` ölçülür):
  1. Saat `delivery_delay_ns = 0` ile kurulur; RX akışı sürekli açıktır, süzgeç için ilk 2 s atılır. Bu saatte `mono_at(T)`, T örneğinin havadaki anı + D_rx'tir.
  2. Araç, bilinen diziyi tek paketlik burst olarak T'ye damgalar ve `send()`'i h = `now_ns()` anında çağırır. Pay L = `mono_at(T)` − h, 1000 µs'den 5 µs adımla indirilir; adım başına 1000 burst.
  3. Burst zamanındadır: `TIME_ERROR` gelmez ve dizi RX'te T'de bulunur. L_min, en az bir burst'ün zamanında çıktığı en küçük paydır; L_min = D_tx + D_rx (D_tx: `send()`'ten FPGA'ya en kısa süre).
  4. İki yön aynı boyda paketi aynı veri yolundan geçirir, bu yüzden eşit sayılır: `delivery_delay_ns` = L_min / 2, en az 19 200. Çevrim ölçümü ikisini ayıramaz; bölüştürme hatası en çok L_min / 2'dir (0 ≤ D_tx, D_rx ≤ L_min) ve araç bunu sonuçla birlikte yazar.
- **Taşma:** t · 10⁹ `int64`'ü 46,08 MS/s'de 200 s'de taşırır (hesap: 2⁶³ / 10⁹ / 46,08·10⁶). Çeviriyi `SampleRatio` yapar, kurucuda sadeleştirilen oranla: ns = ⌊t · p / q⌋, p/q = 10⁹/fs = 3125/144 (46,08 MS/s) veya 3125/72 (23,04 MS/s). Ara çarpım 128 bittir (`slot_clock.cpp`'deki `__extension__ using int128 = __int128;`, `-Wpedantic` uyarısı vermez; başka kullanıcısı yoktur, bu yüzden `arch.h`'de değildir); böylece hiçbir `fs`'de ve çalışma süresinde taşma olmaz. Bölme negatif t'de de aşağı yuvarlar. Ters yön t = ⌊ns · q / p⌋'dur. `slot_start_ns(s) = mono_at(s · slot_samples)`.
- `stepped` kipte `now_ns()` örnek zamanından gelir; `Notifier::wait_until` bu kipte kullanılmaz (mutlak süre duvar saatidir, çağrı hemen döner), sıra adımlı sürücüyle ve `L1::step` ile ilerler (3.3).
- `TimerWheel` hiyerarşiktir: 4 düzey, düzey başına 64 yuva; başlatma, iptal ve bitiş O(1). `next_expiry_ns()`, sıradaki zamanlayıcı içinde bulunulan 64 tiklik bölümdeyse O(1), değilse onun yuvasındaki zamanlayıcı sayısıyla doğrusaldır: hepsi aynı üst yuvadayken 160 zamanlayıcıda (32 UE · 5) 0,45 µs, 1000'de 2,6 µs, 10 000'de 25 µs (ölçüm: `g++ -O3 -march=x86-64-v3`, 2001 çağrının ortancası). `max_ue` = 32 iken (`ran-protocols.md` 1) kabul edilir; RT yolunda çağrılmaz. `core-ctrl`'de `timerfd`, `ran-cp`'de `epoll` süresi, `ran-slot`'ta slot tiki ilerletir. Her thread'in kendi çarkı vardır.
- **`TimerWheel` saat okumaz; gecikme son `advance()`'ten sayılır.** Uyuyup uyanan thread bu yüzden zamanlayıcı kurabilecek olayları işlemeden önce `advance(now)` çağırır; çağırmazsa zamanlayıcı uyku süresi kadar erken biter. `delay_ns ≤ 0` sonraki tikte biter. Zamanlayıcı bu başlangıca göre erken bitmez; en çok bir tik ve sonraki `advance()`'e kadar geç kalır. Geri çağrı içinden `start` ve `cancel` serbesttir, `advance` yasaktır.

---

## 5. SIMD katmanı

İki mimari, iki SIMD arka ucu: x86-64'te AVX2, aarch64'te NEON. Bütün çekirdeklerin skaler eşi ortaktır.

| | x86-64 (i7-1355U) | aarch64 (Orin NX) |
|---|---|---|
| Taban bayrakları | `-march=x86-64-v3` (AVX2, FMA, BMI1/2), `-mtune=alderlake`; g++ 11.4'te var (ölçüm A.7) | `-march=armv8.2-a -mtune=cortex-a78ae`; g++ 11.4'te var (ölçüm A.14) |
| Ek uzantı soneki → bayrak | `_vnni`, `_gfni`, `_aesni` (AES-NI ve PCLMULQDQ), `_vaes`, `_vpclmul` | `_armce`: `+crypto` (AES, PMULL; `orin-nx.md` 5) |
| Hedef derleyici | g++ 11.4 | Aygıtta g++ 13.3 (JetPack 7.2.2, `orin-nx.md` 2.1); çapraz derlemede g++ 11.4 |
| Çekirdek dosyası | `*_avx2.cpp` | `*_neon.cpp` |
| Ortak yardımcılar | `simd/avx2.h` | `simd/neon.h` |
| Bayrakların yeri | `cmake/arch_x86_64.cmake` | `cmake/arch_aarch64.cmake` |

- Tüm kod kendi mimarisinin tabanıyla derlenir. Derleme yalnızca hedef mimarinin çekirdek dosyalarını içerir. Taban uzantısı eksikse süreç açılışta durur.
- **Derleyici kuralı:** kod g++ 11.4 ve g++ 13'te uyarısız derlenir; taban 11.4'tür. 11.4'ün kitaplığında olmayan C++20/23 özellikleri (`std::format`, `<expected>`) kullanılmaz ([GCC11-LIB]). İki sürümü de CI derler (7.4).
- x86-64 ek uzantıları AVX-VNNI, GFNI, AES-NI, PCLMULQDQ, VAES, VPCLMULQDQ yalnızca adı `_vnni.cpp`, `_gfni.cpp`, `_aesni.cpp`, `_vaes.cpp`, `_vpclmul.cpp` ile biten dosyalarda açılır; `x86-64-v3` bunları içermez (`g++ -Q --help=target`). `_aesni.cpp` PCLMULQDQ'yu da açar: NIA1'in GF(2⁶⁴) çarpımı onu kullanır (`ran-protocols.md` 4.4). Bu dosyalar anonim ad alanı dışında satır içi işlev tanımlamaz; başka dosyaya ek komut sızması böyle önlenir.
- Çekirdek arayüzü: her çekirdek ailesi bir işlev tablosudur; imzalar düz türlerdir (`cs16`, `cf32`, `int8_t` işaretçisi ve uzunluk), vektör türü taşımaz. Tablo açılışta bir kez `simd::cpu()` sonucuna göre seçilir. CPU'lar arasında komut seti farkı yoktur (2.1), bu yüzden süreç genelinde tek seçim yeterlidir.

```cpp
struct LdpcKernels { void (*check_node)(/*...*/) noexcept; /*...*/ };
const LdpcKernels& ldpc_kernels() noexcept;   // scalar | avx2 | avxvnni | neon
```

- Her çekirdeğin skaler eşi zorunludur. `GSTACK_SIMD` ortam değişkeni testte tabloyu zorlar (aşağıda); skaler, AVX2 ve NEON yolları aynı testten ve aynı `tests/vectors` verisinden geçer. Tam sayılı çekirdekler bit bit aynı sonucu verir; kayan noktalı çekirdekler testte yazılı hata sınırında kalır.

| `GSTACK_SIMD` | x86-64 | aarch64 |
|---|---|---|
| `scalar` | Skaler | Skaler |
| `native` | Yalnız taban çekirdeği (`_avx2`); ek uzantı kullanılmaz | `_neon`; ek uzantı kullanılmaz |
| `auto` (varsayılan) | Makinenin desteklediği ek uzantılı çekirdek varsa o, yoksa `_avx2` | `_armce` varsa o, yoksa `_neon` |

- Kripto bu tablonun dışındadır: `native`'de de donanım AES'ini kullanmayı sürdürür (`_aesni`, varsa `_vaes`; `_armce`). Skaler AES ve SNOW 3G tablo aramasıyla anahtarı önbellek üzerinden sızdırır; yalnızca `scalar` ile, test için seçilir. Donanım AES'i olmayan CPU'da `scalar` istenmemişse süreç `main()`'den önce durur (`src/common/crypto/kernels.cpp`).
- NEON eşi yazılacak çekirdeklerin listesi `orin-nx.md` 5'tedir; listede olmayanlar aarch64'te skaler yolu kullanır.
- Ortak yardımcılar (`simd/avx2.h`, `simd/neon.h`): karmaşık çarpma, eşlenik çarpma, yatay toplama, doygun paketleme. Genel amaçlı vektör sınıfı yazılmaz; çekirdekler intrinsics ile yazılır.
- Tampon hizası 64 bayttır; çekirdekler hizasız girişi de kabul eder ve test edilir.
- FFTW: Ubuntu amd64 paketi yalnızca `sse2` ve `avx` çekirdekleri içerir, `avx2` içermez (ölçüm A.7). `fftwf_execute` dışındaki FFTW işlevleri thread güvenli değildir ([FFTW]); planlar açılışta tek thread'de kurulur.

### 5.1 Mimari sınırlar (kural)

| # | Kural | Yeri |
|---|---|---|
| 1 | Intrinsics, vektör türleri ve `immintrin.h` / `arm_neon.h` yalnızca `src/common/simd/` ile çekirdek dosyalarında bulunur: adı `_avx2.cpp`, `_neon.cpp` veya ek uzantı sonekleriyle biten dosyalar. Üst katmanlar düz arayüzü çağırır | Tüm `src/` |
| 2 | İşlemciye özgü çağrılar `src/common/arch/arch.h` arkasındadır: `cpu_relax()` (x86: `_mm_pause`), `ticks()` ve `ticks_to_ns()` (x86: `rdtsc`), `cpu_features()` (x86: CPUID). Satır içidir, ek maliyeti yoktur | `src/common/arch/x86_64/`, `src/common/arch/aarch64/` |
| 3 | `-march`, `-mtune` ve `-m*` bayrakları ile dosya soneki → bayrak eşlemesi yalnızca `cmake/arch_<mimari>.cmake`'tedir. Modüllerin `CMakeLists.txt`'i yalnızca `gstack_add_kernels()` çağırır | `cmake/` |
| 4 | Thread'ler arası sıra C++ atomiklerinin `acquire`/`release` anlamıyla yazılır; x86'nın güçlü bellek sıralamasına dayanılmaz. `tsan` denetler | Halkalar, `Notifier`, işçi kuyruğu |
| 5 | **L1 arka uç sınırı, L1–L2 arayüzünün hemen arkasıdır** (`L1` sınıfı ve `L1Ports`, `phy.md` 6.5): `CpuL1` veya `CudaL1`. L2, `src/gnb` ve tik üretimi arka uçla değişmez | `src/phy/processor/`, `src/phy/cuda/` |
| 6 | LDPC çözücünün eşzamansız gönder/tamamlandı arayüzü (`LdpcDecoder`, `phy.md` 4.1) yalnızca `CpuL1`'in içindedir; arka uçları AVX2 ve NEON'dur | `src/phy/ldpc/` |
| 7 | CUDA başlığı içeren tek dosya `src/phy/cuda/cuda_runtime.cu`'dur; `src/phy/cuda/`'nın kalanı g++ ile derlenir. `GSTACK_ENABLE_CUDA = OFF`, `HOST` (GPU'suz test) veya `ON` (`orin-nx.md` 7.1). CUDA'sız derleme her zaman tamamlanır | `src/phy/cuda/` |
| 8 | IQ ve TB belleğini `src/gnb` ayırır (`MappedRegion`, 4.1); GPU'ya `CudaL1` tanıtır. `src/common` ve `src/radio` CUDA'yı görmez | 3.5, 4.1 |

| L1 arka ucu | Makine | Yürütme |
|---|---|---|
| `CpuL1`, AVX2 | i7-1355U | 2.4'teki thread'ler; LDPC `WorkerPool` + `JoinCounter` (4.3, `phy.md` 5.4) |
| `CpuL1`, NEON | Orin NX, yedek yol, 20 MHz | Aynı; thread'ler ve işçi sayısı `orin-nx-cpu.yaml`'dan |
| `CudaL1` | Orin NX | L1'in tamamı GPU'da (`orin-nx.md` 4) |

Seçim `l1_backend` anahtarıyladır; `ldpc_backend` yalnızca `CpuL1` içindir (4.7).

**Performans sınırı:**
- Sanal çağrı yalnızca iş düzeyindedir: bir kod bloğu grubu için bir gönderme ve bir tamamlanma. L1 sınırında slot başına sanal çağrı yoktur; `Notifier`'lar kurulumda bir kez alınır. Kod bloğu, satır, sembol veya örnek başına sanal çağrı yoktur.
- Çekirdek tablosundaki işlev işaretçisi, çekirdek çağrısı başına bir kez izlenir (bir sembol, bir kod bloğu); iç döngü çekirdeğin içindedir.
- Bir arka uç için ortak yola koşul, kopya veya ara tampon eklenmez; gerekiyorsa o arka ucun içinde yapılır.

**Denetim:** `scripts/dev/check_arch.py`, CI `lint` işinde ve yerelde koşar. Şunları izinli yolların dışında bulursa işi düşürür:

| Aranan | İzinli yer |
|---|---|
| `immintrin.h`, `x86intrin.h`, `arm_neon.h`; `_mm_*`, `_mm256_*`; `__m128*`, `__m256*`; NEON türleri ve `v*q_*` intrinsics; `__builtin_ia32_*` | `src/common/simd/`, `src/common/arch/`, kural 1'deki sonekler |
| `cpuid.h`, `__cpuid*`, `__rdtsc*`, `_mm_pause`, satır içi `asm` | `src/common/arch/` |
| Mimari makroları: `__x86_64__`, `__aarch64__`; komut seti makroları: `__AVX2__`, `__FMA__`, `__AES__`, `__ARM_*` ve benzerleri | `src/common/arch/`, `src/common/simd/` |
| `target` özniteliği (`__attribute__((target…))`, `[[gnu::target…]]`) ve `#pragma GCC target` | Hiçbir yer; bayraklar `cmake/arch_*.cmake`'ten gelir |
| `-march=`, `-mtune=`, `-mcpu=`, `-m*` | `cmake/arch_*.cmake` |
| `cuda*.h` ve `cuda*` işlevleri, `*.cu` | `src/phy/cuda/cuda_runtime.cu` |
| `src/radio`, `src/phy`, `src/ran`, `src/core` arasında `#include`; `src/common`'dan dışarı `#include` | Yalnızca `api/` başlıkları; `src/common`'dan hiçbiri (3.5) |
| `src/phy` modülleri arasında `#include` | `src/phy/CMakeLists.txt`'teki `GSTACK_PHY_DEPS_<modül>` yolları, `GSTACK_PHY_HIDDEN_<modül>` altındakiler hariç (`phy.md` 7) |
| `src/ran` modülleri arasında `#include`; `src/ran`'dan `src/common`'ın ayrı kütüphanelerine | `src/ran/CMakeLists.txt`'teki `GSTACK_RAN_DEPS_<modül>` yolları; `GSTACK_RAN_LIBRARIES` içinden yalnızca `GSTACK_RAN_LIBS_<modül>` (`ran-protocols.md` 12) |
| `src/core` modülleri arasında `#include` | `src/core/CMakeLists.txt`'teki `GSTACK_CORE_DEPS_<modül>` ve `GSTACK_CORE_CALLBACKS_<modül>` (`core-network.md` 8.2) |

`#include` derleyicinin gördüğü gibi okunur: yorumlar silinir, `\` ile süren satırlar birleştirilir, `%:include` tanınır. Dosyanın yanında ve `src/` altında bulunmayan ad, modülün eklediği bir `-I` ile ulaşabileceği bütün `src/` başlıklarına göre denetlenir; `src/` dışındaki bir dosyaya da ulaşabiliyorsa hatadır. CMake dosyalarında `-include`, `-imacros` ve `target_precompile_headers` yasaktır: başlığı denetimden saklarlar.

---

## 6. Derleme

### 6.1 CMake düzeni

- CMake 3.22, Ninja, C++20, `CMAKE_CXX_EXTENSIONS OFF`.
- Her modül bir statik kütüphanedir: `gstack_common`, `gstack_radio_api`, `gstack_radio_uhd`, `gstack_phy`, `gstack_phy_cuda` (isteğe bağlı), `gstack_ran_*`, `gstack_core_*`, `gstack_asn1`, `gstack_crypto`, `gstack_gtpu`, `gstack_sctp`. Ortak seçenekler `gstack_options` INTERFACE hedefindedir.
- Yalnızca `gstack_radio_uhd` UHD'ye bağlanır; `GSTACK_ENABLE_UHD=OFF` ile derleme UHD'siz tamamlanır. Yalnızca `gstack_radio_zmq` libzmq'ya bağlanır; `GSTACK_ENABLE_ZMQ` `release`'te `OFF`'tur.
- Çekirdek dosyaları tek işlevle eklenir (`cmake/kernels.cmake`):

  ```cmake
  gstack_add_kernels(<hedef> <dosya>...)
  # ör. gstack_add_kernels(gstack_phy ldpc/cpu/ldpc_dec_scalar.cpp ldpc/cpu/ldpc_dec_avx2.cpp
  #                                   ldpc/cpu/ldpc_dec_vnni.cpp  ldpc/cpu/ldpc_dec_neon.cpp)
  ```

  Modül iki mimarinin dosyalarını da listeler. İşlev `_<sonek>.cpp`'ye bakar: `scalar` her zaman eklenir; sonek hedef mimarinin `GSTACK_ARCH_SUFFIXES` listesindeyse dosya o soneğin bayrağıyla eklenir ve hedefe `GSTACK_HAVE_<SONEK>=1` tanımlanır (tablo seçimi bununla yazılır); diğer mimarinin dosyası atlanır; tanınmayan sonek yapılandırma hatasıdır.
- Yürütülebilirler: `gstack-gnb` (`src/gnb`), `gstack-core`, `gstack-subscriber`, `gstack-rt-probe` (uyanma gecikmesi), `gstack-radio-probe` (akış kaybı ve gecikme), `gstack-sim` (loopback'te gNB + test UE'si).
- Modül bağımlılığı `target_link_libraries` ile yalnızca belgede izin verilen yönde kurulur; döngü CMake hatasıdır.
- Bütün yürütülebilirler ve paylaşılan kütüphaneler `-Wl,-z,relro,-z,now` ile bağlanır (`cmake/options.cmake`, `add_link_options`; `gstack_options`'a bağlanmayan hedefler dahil). Tembel bağlamada bir işlevin ilk çağrısı yazmaçları, içlerinde kalan anahtar parçalarıyla birlikte yığına kaydeder. `link_test` her derlemede bütün bağlama komutlarını ve `readelf` ile `BIND_NOW`'ı denetler.

### 6.2 Presets

| Preset | Bayraklar | Kullanım |
|---|---|---|
| `dev` | `-O2 -g`, `-Werror` | Günlük geliştirme |
| `release` | `-O3 -g`, LTO, isteğe bağlı PGO | Hücre ve kıyaslama |
| `asan` | `-O1 -g`, `address,undefined` | Birim + simülasyon |
| `tsan` | `-O1 -g`, `thread` | Kuyruk, executor, simülasyon |
| `coverage` | `-O0 --coverage` | Kapsam raporu |
| `fuzz` | `clang++-14`, `-O1 -g`, `-fsanitize=fuzzer-no-link,address,undefined`; hedef bağlanırken `-fsanitize=fuzzer` | Bulandırma hedefleri |
| `aarch64-cross` | `cmake/toolchain_aarch64.cmake`, `-O2 -g`, `-Werror` | Dizüstünde aarch64 çekirdek testleri |
| `nvcc-check`, `orin-dev`, `orin-release` | `orin-nx.md` 7.1 | CUDA derleme denetimi; aygıtta yerel derleme |

- `GSTACK_ENABLE_CUDA`: `dev`, `asan`, `tsan`, `coverage` ve `aarch64-cross`'ta `HOST`, dizüstü `release`'inde `OFF` (`orin-nx.md` 7.1).
- `fuzz` clang ister: g++ 11 `-fsanitize=fuzzer`'ı tanımaz. Yalnızca GCC'de bulunan uyarılar (`-Wuseless-cast`, `-Wduplicated-cond`, `-Wlogical-op`) derleyici GNU ise verilir.
- `aarch64-cross`: `aarch64-linux-gnu-g++` 11.4.0, kök `/usr/aarch64-linux-gnu`, `CMAKE_CROSSCOMPILING_EMULATOR = qemu-aarch64-static`; `ctest` testleri qemu ile koşar. Kapsam çekirdekler ve skaler eşleridir, UHD kapalıdır. qemu'da süre ve bellek sırası sınanmaz.
- Diğer preset'ler mimariden bağımsızdır; mimari bayrakları `cmake/arch_<mimari>.cmake`'ten gelir (Bölüm 5).
- Bu makinede GCC 11 TSan ikilisi doğrudan çalışınca "unexpected memory mapping" ile durur; `setarch -R` ile çalışır (ölçüm A.7). clang 14'ün ASan/bulandırma ikilisi de doğrudan çalışınca 100 koşunun 28'inde açılışta çöktü, `setarch -R` ile 100 koşunun hiçbirinde çökmedi (ölçüm A.14). `setarch -R` test preset'inde değildir: `tsan` ve `fuzz` derlemelerinde `gstack_add_test()` ve `gstack_add_fuzz()` (`cmake/testing.cmake`) test komutunun başına ekler.
- `-z now` bütün preset'lerde aynıdır (6.1). Ubuntu'nun g++'ı bunu kendiliğinden verir, clang 14 vermez. `aarch64-cross` ikilileri durağan bağlanır; dinamik bağlayıcıları ve `BIND_NOW` kayıtları yoktur.
- Uyarılar: `-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wold-style-cast -Wuseless-cast -Wduplicated-cond -Wlogical-op -Wnull-dereference -Wdouble-promotion -Wformat=2`; dış başlıklar `SYSTEM`.
- `-ffast-math` yasaktır; yalnızca `-fno-math-errno` ve çekirdek dosyalarında `-ffp-contract=fast`.
- PGO: `GSTACK_PGO=generate|use`. Eğitim yükü `gstack-sim`'in 40 MHz tam yük senaryosudur; `-fprofile-update=atomic`. Kazanç ≥ %5 değilse `release`'te kapalı kalır.
- LTO + PGO + ek uzantı dosyaları birlikte g++ 11.4'te derlenir ve çalışır (ölçüm A.7).

### 6.3 Dış kütüphaneler

Sürümler Ubuntu 22.04 amd64 deposu ve dizüstündeki kurulu durum: `apt-cache policy`, `dpkg -l`. Orin NX'teki karşılıklar `orin-nx.md`'dedir.

| Paket | Sürüm | Kurulu | Kullanım |
|---|---|---|---|
| `libuhd-dev`, `uhd-host` | 4.11.0.0 (Ettus PPA) | Evet | SDR |
| `libfftw3-dev` | 3.3.8 | Evet | FFT |
| `libfmt-dev` | 8.1.1 | Evet | Günlük biçimi |
| `libyaml-cpp-dev` | 0.7.0 | Evet | Yapılandırma |
| `python3-yaml` | 5.4.1-1ubuntu1 | Evet | `rt.sh` (4.9) ve `scripts/ims/gen_site.py` (`ims.md` 6.3) |
| `libsctp-dev` | 1.0.19 | Evet | N2 (SCTP) |
| `libssl-dev` | 3.0.2 | Evet | Kripto (`core-network.md` 3.6) |
| `libsqlite3-dev` | 3.37.2-2ubuntu0.10 | Evet | Abone veritabanı (`core-network.md` 5); 3.51.3'te düzeltilen WAL-reset hatası bu sürümde vardır, yazma kilidiyle önlenir |
| `libgtest-dev` | 1.11.0 | Evet | Birim testi |
| `libbenchmark-dev` | 1.6.1-1 | Evet | Kıyaslama |
| `clang-format-14`, `clang-tidy-14` | 14.0.0-1ubuntu1.1 | Evet | Biçim ve denetim |
| `clang-14` | 14.0.0-1ubuntu1.1 | Evet | `fuzz` preset'i |
| `g++-aarch64-linux-gnu`, `qemu-user-static` | 11.4.0, 6.2 | Evet | `aarch64-cross` preset'i |
| `ccache` | 4.5.1-1 | Evet | Derleme hızı |
| `rt-tests` | 2.2-1 | Evet | `cyclictest` |
| `stress-ng` | 0.13.12-2ubuntu1 | Evet | Gecikme testi yükü |
| `gcovr` | 5.0-2 | Evet | Kapsam |
| `trace-cmd` | 2.9.6-2 | Evet | `osnoise`/`timerlat` |
| `cmake`, `ninja-build`, `g++` | 3.22.1, 1.10.1, 11.4.0 | Evet | Derleme |
| `librohc` | 2.3.0 (kaynaktan, `ExternalProject`) | Hayır; depoda yok | ROHC (`ran-protocols.md` 4.6); LGPL-2.1, dinamik bağlanır |
| `libpcap-dev` | 1.10.1 | **Hayır** | Yalnızca librohc'nin `configure` denetimi |
| `libzmq3-dev` | 4.3.4-2 | Evet | ZMQ köprüsü; yalnızca test (3.2) |
| Kamailio | Dal 6.1, commit `45d57b250b00c33aa430fafda6908da32beabe41`; kaynaktan, `scripts/ims/build_kamailio.sh` | Hayır | IMS sunucusu; ayrı süreç, gStack'e bağlanmaz. 6.1.6 etiketi gereken dört düzeltmeyi içermez (`ims.md` 6.2) |
| `libmnl-dev` | 1.0.4-3build2 | **Hayır** | Yalnızca Kamailio'nun derlemesi |

ASN.1 derleyicisi mouse07410/asn1c'dir, commit `2483a0168f2c6854f7cd59f39fd18fd9f19a8487`'ye sabitlenir; v1.5.3 UTF8String kısıtını yanlış kodlar (`ran-protocols.md` 8.1). CMake `ExternalProject` ile derlenir; derlemeden önce `src/common/asn1/asn1c.patch` uygulanır. Derlemesi `autoconf`, `automake`, `libtool`, `bison`, `flex`, `make` ve `patch` (2.7.6) ister; hepsi kuruludur. Boost doğrudan kullanılmaz. Diameter için genel kütüphane kullanılmaz; kodlaması `src/core/dia/`'dadır (`ims.md` 6.5).

---

## 7. Test

### 7.1 Katmanlar

| Katman | Etiket (`ctest -L`) | İçerik | Nerede |
|---|---|---|---|
| Birim | `unit` | Her modül, sahte arayüzlerle; `InlineExecutor` | CI + yerel |
| Karşılaştırma | `unit` | SIMD ↔ skaler, `tests/vectors` referansları (dosya biçiminin tanımı `tests/reference/common/vecfile.py`'nin başındadır) | CI + yerel |
| Karşı uç | `peer` | `tests/reference` modeli ve çözücüleri ↔ Sionna ve OAI (`GSTACK_PEERS_DIR`; tanımlıysa ama dizin yoksa test düşer). Varsayılan ön ayarlarda koşmaz: `ctest --preset peer` | Yalnız yerel; `tests/reference`, `tests/vectors` veya uç sürümü değişince zorunlu |
| Bulandırma | `fuzz` | Ağdan veya havadan gelen her çözücü; `-fsanitize=address,undefined` | CI (kısa), yerel (uzun) |
| Simülasyon | `sim` | `stepped` loopback: gNB + test UE'si + çekirdek; kayıt, PDU oturumu, trafik | CI + yerel |
| Kıyaslama | `bench` | `libbenchmark`, sabit frekans, sabit CPU | Yalnız yerel |
| Gerçek zaman | `rt` | `gstack-rt-probe`, `realtime` loopback | Yalnız yerel |
| Donanım | `hw` | B206mini-i: akış, geri besleme, telefon | Yalnız yerel |
| Dayanıklılık | `soak` | 1 s / 24 s hücre çalışması | Yalnız yerel |

`gstack_add_test()` her test programına `cmake/test_core_limit.cpp`'yi ekler: yumuşak `RLIMIT_CORE` `main()`'den önce 1 bayt olur ve ölüm testleri `core_pattern`'deki çökme raporlayıcısını (Ubuntu'da apport) başlatmaz. Boruya dökümde sınır 0 bunu önlemez (core(5), "Piping core dumps to a program"), 1 önler ([Linux 6.8, `do_coredump()`](https://github.com/torvalds/linux/blob/v6.8/fs/coredump.c#L591)).

Uzun test programı `gstack_add_test(... SHARDS n)` ile bölünür: testleri `<ad>.0` … `<ad>.<n−1>` ctest girdilerine dağıtılır (GoogleTest'in `GTEST_TOTAL_SHARDS` ve `GTEST_SHARD_INDEX` değişkenleri), `TIMEOUT` her parçaya ayrı uygulanır ve testsiz kalan parça düşer.

`soak` etiketi, uzun gerçek zaman koşularının yanında uzun istatistik testlerini de kapsar; varsayılan `ctest` onları koşmaz.

### 7.2 Başarı ölçütleri

| Test | Ölçüt |
|---|---|
| Birim, karşılaştırma, simülasyon | %100 geçiş; `asan` ve `tsan` temiz |
| Bulandırma (CI) | Hedef başına 60 s, çökme yok; bulunan girdi `tests/vectors/fuzz`'a eklenir |
| Kapsam | `common`, protokol codec'leri ≥ %90 satır (hedef) |
| Kıyaslama | `tests/bench/baseline/<makine>.json`'a göre ortanca gerileme ≤ %5 (`phy.md` 5.4 ile aynı sınır) |
| RT gecikmesi | 2.7'deki kabul tablosu; yalnızca 2.8 ayarları uygulanmış sistemde |
| CPU doluluğu | `rt_load` ≤ %70 (2.4) |
| USB akışı | `gstack-radio-probe`, 46,08 MS/s sc12 tam çift yön, 1 saat: `slot_lost_tx = rx_overflow = rx_seq_error = 0`; paketler slota hizalı |
| Slot bütçesi | 2.6'daki her adımın p99,99'u hedef içinde; `dl_slot_missed = sched_late = deadline_hit = ul_due_missed = 0` |
| Dayanıklılık, 20 MHz | 24 saat, telefon bağlı ve trafikli: kopma 0, RX/TX hata sayaçları 0, throttle artışı 0, RSS artışı ≤ %1 (ilk 10 dakikadan sonra) |
| Dayanıklılık, 40 MHz | Aynı ölçüt ve `ldpc_iter_capped = 0`; 20 MHz geçtikten sonra |

Dayanıklılık ve 40 MHz testlerinde grafik oturum ve geliştirme araçları kapalıdır (2.4).

### 7.3 Dayanıklılık testi

- `scripts/test/soak.sh <süre> <config>`: hücreyi başlatır, telefonda trafik üretir, metrik dosyasını her dakika denetler, ilk ihlalde izlemeyi saklar ve test sonunda tek satır sonuç verir.
- 24 saatin dayanağı: srsRAN'da USRP B205mini + Raspberry Pi 5, 20 MHz ile bildirilen "late"/"underflow" duruşu birkaç saat ile yaklaşık 12 saat arasında ortaya çıkmıştır ([SRS-1475]).

### 7.4 GitHub Actions

- Herkese açık depoda standart çalıştırıcılar ücretsizdir ([GHA-BILL]). `ubuntu-22.04` çalıştırıcısı 4 vCPU, 16 GB RAM'dir ([GHA-RUN]).
- aarch64 işi `ubuntu-24.04-arm` çalıştırıcısında yerel derlenir (4 vCPU, 16 GB, açık depoda ücretsiz; [GHA-RUN]): Orin NX ile aynı Ubuntu sürümü ve g++ 13. `GSTACK_ENABLE_CUDA=HOST`; `nvcc` CI'da koşmaz.
- İşler: `lint` (clang-format, `check_arch.py`), `tidy` (clang-tidy; sıralı dosya listesi 4 parçaya bölünür, `tidy.sh --part`), `build` (`dev` + `release`), `test` (`asan`, `tsan`, `coverage`; `unit` + `sim`), `fuzz`, `arm64` (`dev`; `unit` + `sim`, NEON testleri).
- **CI'da UHD yoktur:** bütün işler `GSTACK_ENABLE_UHD=OFF` ile derlenir. Ubuntu 22.04'ün deposundaki UHD 4.1'dir, sürücü 4.11 ister (6.3) ve üçüncü taraf paket deposu CI'ya eklenmez. UHD sürücüsü yalnız yerelde derlenir ve sınanır; ayrı bir UHD'siz iş gerekmez.
- Test koşan işler testlerden önce çekirdeğin SCTP modülünü yükler (`scripts/dev/load_sctp.sh`; gerekirse `linux-modules-extra-$(uname -r)` paketinden). Modül yoksa iş açık iletiyle düşer.
- İş akışının ortam değişkenleri `APT_` veya `GSTACK_` ile başlar: `INSTALL` gibi bir ad, asn1c'yi derleyen `configure` ve `make`'e de geçer.
- CI'da süre ölçülmez: paylaşılan sanal CPU'nun frekansı ve komut seti denetimimizde değildir. x86 işlerinin başında `avx2` ve `fma` denetlenir.
- Kıyaslama, RT, donanım ve dayanıklılık yalnızca hedef makinelerde koşar; ölçütler makine başınadır. Sonuç `tests/bench/results/` altına makine ve commit bilgisiyle yazılır.
- `main`'e gönderilen her commit yerelde `dev` + `asan` testlerinden geçmiş olmalıdır.

### 7.5 Komşu yük testi: USB ve radyo ↔ LDPC

Soru: CPU 4–5'teki USB ve radyo yükü, aynı L2'deki CPU 6–7 işçilerini ne kadar yavaşlatır (2.4)?

| Aşama | Yük | Nasıl | Ne zaman |
|---|---|---|---|
| 1, SDR'siz | Yapay: CPU 4'te 55,6 µs'de bir 7696 baytlık paket yazma ve uyandırma (F95); CPU 5'te paket başına RX ve TX dönüştürmesi, 64 USB tamponu ve 20 slotluk halkalar üzerinde (F90) | `tests/bench/ldpc_neighbor`; hız × 1 ve × 2; 20 ve 40 MHz | Çözücü ve dönüştürücü hazır olunca; her sürümde |
| 2, SDR'siz | Aynısı, sabit frekans ve 2.8 yalıtımıyla | Aynı program | 2.8 uygulanınca |
| 3, SDR'li | Gerçek tam çift yön akış: `gstack-radio-probe` + aynı LDPC yükü | `tests/hw/ldpc_with_stream` | B206mini-i bağlanınca |

- Ölçüt: CPU 6 ve 7'de `ldpc_cycle_ratio` p99 ≤ 1,20 ve 1 saatte `ldpc_iter_capped` = 0. Aşılırsa işçi yerleşimi `phy.md` 5.4 modeliyle yeniden hesaplanır.
- 1. aşamanın ön ölçümü yapıldı: × 1 hızda ≤ 1,04, × 2 hızda ≤ 1,11 (ölçüm A.13).

---

## 8. Kod standardı

### 8.1 Biçim ve adlandırma

- `.clang-format`: Google tabanlı, sütun 100, girinti 2, işaretçi sola. `clang-tidy`: `bugprone-*`, `performance-*`, `concurrency-*`, `cppcoreguidelines-*` seçili alt küme.
- Türler `CamelCase`, işlev ve değişkenler `snake_case`, sabitler `kCamelCase`, üyeler sondaki `_`, dosyalar `snake_case.{h,cpp}`, ad alanı `gstack::<modül>`, makrolar `GSTACK_*`.
- Birimler adda: `_us`, `_hz`, `_db`, `_dbfs`, `_slots`, `_samples`. Zaman türleri karıştırılmaz: `SampleTime`, `SlotPoint`, `std::chrono` ayrı türlerdir.
- 3GPP'den gelen her tablo ve formülün yanında madde ve sürüm yorumu bulunur (`// TS 38.214 V17.16.0 Table 5.1.3.1-2`).
- **Kod yorumları İngilizcedir** (karar); tanımlayıcılar, günlük ve hata metinleri de İngilizcedir. Belgeler ve commit mesajları Türkçedir. Yorum, kodun ne yaptığını değil nedenini yazar.
- Başlıklar kendi başına derlenir; `#pragma once`. Üretilmiş tablolar `*/tables/` altındadır, elle değiştirilmez, üreten betik depodadır. ASN.1 kodu derleme dizinine üretilir, depoya girmez (`ran-protocols.md` 8.2).

### 8.2 RT yolunda yasaklar

RT yolu = F öncelikli thread'lerde çalışan her işlev. Bu işlevler `GSTACK_RT` ile işaretlenir ve `noexcept`'tir. `GSTACK_RT`, `src/common/rt/rt_path.h`'de tanımlıdır; başlık başka başlık içermez, bu yüzden her modül kullanabilir. Sahibi, aşağıdaki kanca (`rt_guard`) ile birlikte C4 paketidir. `ran-up` (F50) ve `core-upf` (F10) soket, TUN ve `epoll` çağrısı yapabilir; diğer yasaklar onlarda da geçerlidir. RT yolunda şunlar yasaktır:

- `new`, `malloc`, `std::vector` büyümesi, `std::string` oluşturma, `std::function`, `std::shared_ptr`
- `std::mutex`, `condition_variable`, bloklayan `future`, `join`
- Sistem çağrısı (`Notifier`'ın futex'i, `FdNotifier`'ın `eventfd` yazması (yalnız uyuyan `ran-up`, `ran-cp` veya `core-ctrl` için; `ran-slot`, `ran-up` ve `core-upf` yapar; bekleyen tüketici `disarm()` ile okur), `ran-slot`'un `sched_yield`'i ve `src/radio/uhd` içindeki UHD çağrıları dışında; `CudaL1`'in `l1-dl` ve `l1-ul`'unda `cudaGraphLaunch`, `cudaEventRecord`, `cudaStreamWaitEvent` serbesttir), dosya G/Ç, `printf`, biçimlendirme
- İstisna atma, `dynamic_cast`, sınırsız döngü, girdiye bağlı özyineleme
- `rand()`, `std::chrono::system_clock`

Denetim: `rt_guard` kancası (`tests/common/rt_guard/`), `RtScope` içindeki thread'de `malloc` ailesini (`free` dahil) ve bloklayan `pthread`/`sem` çağrılarını yakalar; ihlal, çağrı yolunu yazıp süreci düşürür. Diğer yasaklar (başka sistem çağrıları, dosya G/Ç, biçimlendirme) incelemede aranır.

- Kanca `dev`, `release` ve `coverage`'da bütün gtest programlarına bağlanır; hazır programa `LD_PRELOAD` ile verilir. `asan` ve `tsan`'da (aynı işlevleri kendileri değiştirir) ve statik bağlanan `aarch64-cross`'ta yoktur.
- **Denetim yalnızca `RtScope` içindedir** (`common/rt/guard.h`): birim testi, denetlenecek çağrıyı bu bloğa alır; FIFO `rt::Thread`'in girişi kendiliğinden içindedir (4.9). `src/radio/uhd` gibi izinli çağrılar `RtExemption` ile sarılır.
- "İhlal 0" kanıtı olan test programı `GSTACK_REQUIRE_RT_GUARD();` yazar (`tests/common/rt_guard/require.h`): kanca bağlı değilse veya hiç `RtScope` açılmadıysa program düşer.
- `realtime: off` koşusu kanıt sayılmaz: o kipte FIFO thread yoktur, `RtScope` açılmaz.

### 8.3 Kod inceleme ölçütleri

1. Değişiklik bir belgedeki karara dayanır; yoksa önce belge güncellenir.
2. Yeni davranışın testi vardır; hata düzeltmesi önce başarısız olan testle gelir.
3. 8.2 yasakları, veri yarışı ve ömür hataları denetlenmiştir; `asan` ve `tsan` temizdir.
4. RT yolundaki değişiklikte önce/sonra kıyaslama sonucu vardır.
5. Ağ girdisi uzunluk ve aralık denetiminden geçer.
6. 3GPP referansları belge, sürüm ve madde içerir ve metinle karşılaştırılmıştır.
7. Belirti gizlenmez: zaman aşımı artırma, yeniden deneme veya hata yutma ancak kök neden yazılıysa kabul edilir.
8. Dış projelerden kod kopyası yoktur.
9. Bağımlılık yönü 3.5'teki gibidir; işlemciye özgü kod 5.1'deki yerlerin dışına çıkmaz; üst katman imzasında vektör türü yoktur, sanal çağrı iş düzeyinin altına inmez.
10. Yeni SIMD çekirdeği skaler ve AVX2 yollarıyla, `orin-nx.md` 5'in listesindeyse NEON yoluyla birlikte gelir; eksik yol, `plan/`'daki iş numarasıyla yazılır.
11. Kod g++ 11.4 ve g++ 13'te uyarısız derlenir (5).

### 8.4 Commit

```
<modül>: <emir kipinde özet, en çok 72 karakter>

<neden ve nasıl; gerekirse ölçüm sonucu>
```

- Modül: `common`, `radio`, `phy`, `ran`, `gnb`, `core`, `build`, `test`, `docs`, `scripts`.
- Bir commit tek konudur ve tek başına derlenip testleri geçer.
- Mesajda araç imzası, ortak yazar satırı veya kişisel bilgi bulunmaz.

---

## 9. Dizin ağacı

```
/
├── CMakeLists.txt, CMakePresets.json, .clang-format, .clang-tidy, .gitignore
├── .github/workflows/        ci.yml
├── cmake/                    options.cmake, modules.cmake, kernels.cmake, layers.cmake, dependencies.cmake,
│                             testing.cmake, bench_main.cpp, arch_x86_64.cmake, arch_aarch64.cmake,
│                             toolchain_aarch64.cmake, sanitizers.cmake, pgo.cmake, FindFFTW3f.cmake
├── docs/                     architecture.md, platform.md, phy.md, ran-protocols.md, core-network.md,
│                             ims.md, orin-nx.md
├── plan/                     yol haritası ve iş paketleri
├── src/
│   ├── common/               types.h, result.h, buffer/, exec/, rt/, log/, metrics/, trace/,
│   │                         config/, time/, simd/, arch/, asn1/, crypto/, gtpu/, sctp/
│   ├── radio/                api/, uhd/ (sc12_avx2.cpp, sc12_neon.cpp dahil), file/, loopback/ (ChannelHub),
│   │                         zmq/ (test UE'si köprüsü)
│   ├── phy/                  phy.md Bölüm 7; çekirdekler modül içinde *_avx2.cpp, *_neon.cpp;
│   │                         üretilmiş tablolar ldpc/tables/ ve polar/tables/;
│   │                         processor/: CpuL1; cuda/: CudaL1 (orin-nx.md 4.12)
│   ├── ran/                  ran-protocols.md Bölüm 12 (kitaplık; app/ yerine src/gnb)
│   ├── gnb/                  gstack-gnb: app/ (kurulum, yapılandırma, bellek), front_end/ (radio-rx, radio-tx,
│   │                         radio-evt, tik, burst sınırları, radyo durum makinesi)
│   ├── core/                 core-network.md 8.1: app/ (gstack-core), nas/, security/, udm/, ausf/, amf/,
│   │                         smf/, pcf/, upf/, dia/ (Diameter: Cx ve Rx sunucusu, ims.md 6.5)
│   ├── sim/                  gstack-sim: test UE'si ve loopback senaryoları
│   └── tools/                rt_probe/, radio_probe/, gpu_probe/ (orin-nx.md), subscriber/
├── tests/
│   ├── common/, radio/, phy/, ran/, gnb/, core/   birim testleri
│   ├── ims/                  sahte UE, sahte Rx/Cx ucu, SIPp senaryoları (ims.md 10.1)
│   ├── e2e/                  stepped simülasyon senaryoları
│   ├── fuzz/                 hedefler
│   ├── bench/                kıyaslamalar, baseline/, results/
│   ├── hw/                   donanım testleri
│   ├── vectors/              referans verisi, fuzz/ derlemi
│   └── reference/            bağımsız referans üreticileri (phy.md 8.1)
├── configs/
│   ├── gnb/                  n78_20mhz.yaml, n78_40mhz.yaml
│   ├── core/                 core.yaml
│   ├── kamailio/             IMS sunucusunun yapılandırması (ims.md 6.3)
│   ├── radio/                b206mini.yaml, loopback.yaml, file.yaml, zmq.yaml, zaman düzeltmeleri
│   ├── host/                 i7-1355u.yaml, orin-nx.yaml, orin-nx-cpu.yaml (4.9)
│   └── sim/                  kanal ve UE senaryoları
└── scripts/
    ├── fetch_asn1.py         ran-protocols.md 8.2
    ├── host/                 rt.sh, net.sh (check|apply|revert), systemd/,
    │                         boot/ (read_plan.py, grub_entry.sh, grub_menu.py, extlinux_entry.py,
    │                         replace_file.py; rt.sh kullanır)
    ├── ims/                  build_kamailio.sh, gen_site.py, patches/ (ims.md 6.2, 6.3), test betikleri
    ├── test/                 soak.sh, hw_loopback.sh, bench_compare.py
    └── dev/                  format.sh, tidy.sh, check_arch.py, load_sctp.sh, trace2perfetto.py
```

- CSCF kodu depoda yoktur; `src/ims/` dizini açılmaz. IMS'in 5G tarafı `src/core/pcf`, `src/core/udm` ve `src/core/dia`'dadır.

systemd birimleri (`scripts/host/systemd/`):

| Birim | İçerik |
|---|---|
| `gstack-rt.service` | `Type=oneshot`, `RemainAfterExit=yes`; `rt.sh apply --runtime` / `revert --runtime` (2.8), plan `GSTACK_HOST_PLAN` ile verilir; ikisi de root'a ait `/opt/gstack` altındadır (2.8). `[Install]` yoktur: `gstack-gnb.service` başlatır, normal önyükleme değişmez. `StopWhenUnneeded=yes`: hücre durunca ayarlar geri alınır, `Restart=` ile yeniden başlarken alınmaz; elle başlatılırsa hemen durur. `irqbalance.service` ile sıra (`After=`) kurulmaz: `revert` onu yeniden başlatır ve sıra, durdurma işini kilitler. Önyükleme girdisi bir kez elle kurulur (`rt.sh apply <plan>`) |
| `gstack-net.service` | `core-network.md` 6.7 |
| `gstack-core.service` | `core-network.md` 6.7; ek olarak `LimitRTPRIO=10`, `LimitNICE=-10` (`core-upf` F10, `core-ctrl` nice −10), `LimitMEMLOCK=1G` (Orin NX'te `2G`; `mlockall`, 4.9) |
| `gstack-gnb.service` | `Requires=` ve `After=gstack-rt.service`, `After=gstack-core.service`; `User=` root olmayan kullanıcı; `LimitRTPRIO=99`, `LimitMEMLOCK=1G` (Orin NX'te `2G`), `LimitNICE=-10`; `Restart=on-failure`. Orin NX'te CUDA ortam değişkenleri `orin-nx.md` 2.6'dadır |
| `gstack-ims-pcscf.service`, `gstack-ims-icscf.service`, `gstack-ims-scscf.service` | `ims.md` 6.6. OTHER, `CPUAffinity=8 9` (Orin NX: `0 1`); `CAP_NET_ADMIN` yalnızca P-CSCF'dedir |
| `gstack-core.service.d/ims.conf` | `ims.md` 6.6; yalnızca IMS kuruluysa |

---

## 10. Açık noktalar

### Kullanıcı kararı gerekenler

| # | Konu | Belgedeki varsayım |
|---|---|---|
| P1 | 10 MHz harici referans (GPSDO/OCXO) var mı? | Yok; `clock_source=internal` ile başlanır |
| P2 | 2.8'deki sistem ayarları ve ayrı GRUB girdisi uygulanabilir mi (root gerekir)? RT kipinde masaüstü yalnızca CPU 8–9'u, 1,5 GHz'te kullanır; 40 MHz ve dayanıklılık testlerinde grafik oturum kapalıdır. | Evet |
| P3 | Geliştirme paketleri kuruldu (2026-12-23). Kalan: ROHC için `libpcap-dev`, Kamailio derlemesi için `libmnl-dev` kurulsun mu (sisteme kurulum root ister)? Geliştirmede root gerekmez: imzalı Ubuntu paketi kullanıcı dizinine açılır (`plan/work-packages.md` 3). Kamailio kaynaktan `/opt/gstack` altına kurulur. | Evet |
| P4 | RT ölçütü aşılırsa makine Ubuntu Pro'ya bağlanabilir mi (6.8 RT çekirdek için gerekir, Livepatch kapanır)? | Ölçüme bağlı |
| P5 | B206mini-i ne zaman bağlanabilir? USB'de görünmüyor; 1.x ve 2.6 varsayımları donanımla ölçülecek. | — |

### Doğrulanamadı

- Doğrulanamadı: B206mini-i'nin iç saat doğruluğu; veri sayfası vermiyor. ±2,0 ppm, B200mini ailesinin 2019 veri sayfasındandır.
- Doğrulanamadı: B206mini-i'ye özgü MCR aralığı ve 56 MHz üstü uyarısının bu model için geçerliliği; kılavuz aralığı B200 serisi için veriyor.
- Doğrulanamadı: 46,08 MS/s çift yön akışın bu makinede kayıpsızlığı, `d` gecikmesinin USB bileşenleri (geçiş, kesme → `usb-evt`), paket başına `recv`/`send` çağrı süresi, CPU 4 doluluğu, ATR anahtarlama süresi; aygıt bağlı değildi.
- Doğrulanamadı: 20 MHz'te ilk RX örneğinin gecikmesi k0 ve 1 tiklik oynaması; süzgeç hazır bloktur. 40 MHz'teki 7 tik kaynak kodundan sayıldı, aygıtta ölçülmedi.
- Doğrulanamadı: çalışırken `STOP`/`START` yazmalarının süresi (USB gidiş dönüşü).
- Doğrulanamadı: gerçek USB akışının CPU 6–7'deki LDPC işçilerine etkisi; plan 7.5.
- Doğrulanamadı: arayüz taslaklarının g++ 13'te uyarısız derlendiği; bu makinede g++ 13 yok, CI'da sınanır.
- Doğrulanamadı: TX yolunun (DUC + AD9361) dijital gecikmesi; `tx_tail` = 9,98 µs'nin yettiği 3.4 ölçümüyle doğrulanacak.
- Doğrulanamadı: UHD taşma yolunun gerçek süresi ve taşmadan sonra yapılan STOP/START'ın bu aygıtta hizayı koruduğu; kaynak kodundan çıkarıldı.
- Doğrulanamadı: 2.8 ayarlarının gecikmeye etkisi ve 2.7 kabul ölçütünün tuttuğu; ayarlar root gerektirdiği için uygulanmadı. 2.3'teki tüm ölçümler yalıtımsızdır, C-state'siz olanlar `pause` döngüsüyle dolaylıdır.
- Doğrulanamadı: 2.8 ayarlarının pil süresine, boşta ısıya, sese ve uyku/uyanmaya etkisi; ayarlar uygulanmadı. Menünün elektrik kesintisinde bütün kaldığı gerçek diskte denenmedi, GRUB ve çekirdek kaynak kodundan çıkarıldı.
- Doğrulanamadı: sabit frekansta uyanma gecikmesi; 2.3, 2.4 ve 2.6'daki uyanma ölçümleri serbest frekanstadır (E ≤ 3,7 GHz).
- Doğrulanamadı: 1,5 / 2,1 GHz'te tam hücre yükünün 17 W içinde kaldığı; değerler 12 CPU'nun AVX2 yükünden alınmıştır (2.2).
- Doğrulanamadı: denetim koşusunda CPU 4'te görülen 3594 µs'nin kaynağı.
- Doğrulanamadı: Wi-Fi veya Ethernet sürücüsünün hücre tepe hızındaki CPU 8–9 maliyeti; UPF ve NAT ölçümü veth üzerinde yapıldı.
- Doğrulanamadı: IMS sunucusu, `ran-cp` ve `core-ctrl`'ün CPU yükü; 2.4'te %5 varsayıldı.
- Doğrulanamadı: P çekirdeklerde C-state yokken kalan 600 µs'lik aykırı değerlerin kaynağı. Aday: `i915` kesmesi CPU 3'e, yani CPU 2'nin HT kardeşine düşüyor (2 667 759 kesme, `/proc/interrupts`).
- Doğrulanamadı: 17 W uzun dönem sınırının üretici ayarıyla yükseltilebilirliği.
- Doğrulanamadı: AVX2'li derlenmiş FFTW'nin Ubuntu paketine göre kazancı; ölçülmedi.
- Doğrulanamadı: `ubuntu-22.04` GitHub çalıştırıcısının kaldırılma tarihi; duyurulmuş bir tarih bulunamadı ([GHA-IMG]).
- Doğrulanamadı: 2.6, 4.6 ve 7.2'de "hedef" yazan süreler; üretim kodu yokken ölçülemez.

---

## 11. Kaynaklar

| Kısaltma | Kaynak |
|---|---|
| B206 | USRP B206mini-i Specifications, 379222A-01, 2025-08-22: https://www.ettus.com/wp-content/uploads/2025/09/usrp_b206mini-i_specifications.pdf |
| B200mini | USRP B200mini Series Data Sheet: https://www.ettus.com/wp-content/uploads/2019/01/USRP_B200mini_Data_Sheet.pdf |
| UHD-B200 | UHD kılavuzu, B2x0: https://files.ettus.com/manual/page_usrp_b200.html |
| UHD-GEN | UHD kılavuzu, genel notlar: `host/docs/driver_usage/general.dox`, etiket v4.11.0.0 |
| UHD-X3X0 | UHD kılavuzu, X3x0 yapılandırma: `host/docs/devices/usrp_x3x0_config.dox`, etiket v4.11.0.0 |
| UHD-SRC | UHD kaynak kodu, etiket v4.11.0.0, commit 0d7ed3b: https://github.com/EttusResearch/uhd/tree/v4.11.0.0 (`host/lib/usrp/b200`, `host/lib/usrp/cores`, `host/lib/convert`, `host/lib/transport`, `host/lib/utils`, `fpga/usrp3/top/b2xxmini`, `fpga/usrp3/lib/{vita_200,dsp,timing,radio_200,control}`) |
| 104 | ETSI TS 138 104 V17.23.0: https://www.etsi.org/deliver/etsi_ts/138100_138199/138104/17.23.00_60/ts_138104v172300p.pdf |
| 133 | ETSI TS 138 133 V17.23.0: https://www.etsi.org/deliver/etsi_ts/138100_138199/138133/17.23.00_60/ts_138133v172300p.pdf |
| 211 | ETSI TS 138 211 V17.11.0: https://www.etsi.org/deliver/etsi_ts/138200_138299/138211/17.11.00_60/ts_138211v171100p.pdf |
| 331 | ETSI TS 138 331 V17.18.0: https://www.etsi.org/deliver/etsi_ts/138300_138399/138331/17.18.00_60/ts_138331v171800p.pdf |
| KPARAM | Linux 6.8 `Documentation/admin-guide/kernel-parameters.txt`: https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/kernel-parameters.txt |
| RTGRP | Linux "Real-Time group scheduling": https://docs.kernel.org/scheduler/sched-rt-group.html |
| ABI-PM | Linux 6.8 `Documentation/ABI/testing/sysfs-devices-power`: https://github.com/torvalds/linux/blob/v6.8/Documentation/ABI/testing/sysfs-devices-power |
| GRUB-EXT2 | GRUB 2.06 `grub-core/fs/ext2.c`, `EXT2_DRIVER_IGNORED_INCOMPAT` (`needs_recovery` yok sayılır, günlük işletilmez): https://github.com/rhboot/grub2/blob/grub-2.06/grub-core/fs/ext2.c |
| LNX-SYNC | Linux 6.8 `fs/sync.c`, `sync_filesystem()`: https://github.com/torvalds/linux/blob/v6.8/fs/sync.c |
| LNX-XHCI | Linux 6.8 `drivers/usb/host/xhci-pci.c`, satır 540: https://github.com/torvalds/linux/blob/v6.8/drivers/usb/host/xhci-pci.c |
| LIBUSB | libusb 1.0.25 `libusb/io.c`: https://github.com/libusb/libusb/blob/v1.0.25/libusb/io.c |
| IRQB | irqbalance 1.8.0 kılavuzu: https://github.com/Irqbalance/irqbalance/blob/v1.8.0/irqbalance.1 |
| RT-REL | Real-time Ubuntu sürümleri: https://ubuntu.com/real-time/docs/latest/reference/releases/ |
| RT-PRO | Real-time çekirdeği etkinleştirme: https://ubuntu.com/pro-client/docs/en/docs/howtoguides/enable_realtime_kernel/ |
| RT-BLOG | Canonical, Real-time Ubuntu: https://ubuntu.com/blog/enable-real-time-ubuntu |
| PRO | Ubuntu Pro: https://ubuntu.com/pro |
| GCC11-LIB | libstdc++ 11.4 durum tablosu: https://gcc.gnu.org/onlinedocs/gcc-11.4.0/libstdc++/manual/manual/status.html |
| FFTW | FFTW 3 kılavuzu, thread güvenliği: https://www.fftw.org/fftw3_doc/Thread-safety.html |
| SIGMF | SigMF belirtimi v1.2.6: https://sigmf.github.io/SigMF/index.html |
| GHA-RUN | GitHub çalıştırıcıları: https://docs.github.com/en/actions/reference/runners/github-hosted-runners |
| GHA-BILL | GitHub Actions ücretlendirme: https://docs.github.com/en/billing/concepts/product-billing/github-actions |
| GHA-IMG | Çalıştırıcı imajları: https://github.com/actions/runner-images |
| SRS-COTS | srsRAN, COTS UE belgesi: https://docs.srsran.com/projects/project/en/latest/tutorials/source/cotsUE/source/index.html |
| SRS-1475 | https://github.com/srsran/srsRAN_Project/issues/1475 |

---

## Ek A. Ölçümler (2026-12-23)

Koşul: i7-1355U, 6.8.0-149-generic, `intel_pstate`, `powersave` yönetici, EPP `performance`, şebeke gücü, masaüstü ve başka süreçler açık. Deneme programları depoda değildir; kalıcı karşılıkları `src/tools/rt_probe` ve `tests/bench`'tir.

| # | Ölçülen | Komut / yöntem |
|---|---|---|
| A.1 | Topoloji, önbellek, frekans, C-state, güç sınırı, sistem ayarları, UHD | `lscpu -e`; `/sys/devices/system/cpu/cpu*/{cache,cpufreq,cpuidle}`; `/sys/class/powercap/*/constraint_*`; `sysctl`; `ulimit -r -l -e`; `/proc/interrupts`; `lsusb -t`; `lspci`; `uhd_config_info --print-all`; `pro status`; `/boot/config-$(uname -r)` |
| A.2 | Komut seti eşitliği | `sched_setaffinity` ile her CPU'da CPUID yaprak 7/0, 7/1 ve 0x10 |
| A.3 | Uyanma gecikmesi (2.3) | `clock_nanosleep(TIMER_ABSTIME)`, 500 µs, F90, CPU başına 120 000 örnek (580 s'de 1 160 000, 420 s'de 840 000); `mlockall`. Denetim koşusu: aynı yöntem, bağımsız yineleme. `cyclictest -a 0,2,4,5,6,7,10,11 -t 8 -p 90 -m -i 500 -d 0 -D 60 -q -h 5000` (root'suz: `/dev/cpu_dma_latency` açılamadı, C-state açık) |
| A.4 | Çekirdekler arası gecikme | Atomik ping-pong 200 000 tur; futex uyandırma 20 000 örnek; CPU çiftleri 0-1, 0-2, 0-5, 4-5, 4-9. `Notifier` taslağı: 200 000 tur ve 3 bekleyenli 50 000 tur, TSan ve ASan/UBSan ile |
| A.5 | HT ve küme etkisi | 14×1536 noktalı `fftwf` (`FFTW_PATIENT`), 60 000 tekrar, ortanca; diğer CPU'larda aynı yük |
| A.6 | Sürdürülebilir frekans | AVX2 FMA döngüsü, 12 CPU 120 s ve 4 CPU 60 s; 5 s'de bir `scaling_cur_freq`, `x86_pkg_temp` |
| A.7 | Dönüştürücüler, FFTW, derleyici | `uhd::convert::get_converter`, 23 040 örnek, 5 000 tekrar; `strings libfftw3f.so.3`; örnek CMake projesi, `dev`/`release`/`asan` preset'leri; `g++ -fprofile-generate/-use -flto`; TSan ikilisi `setarch -R` ile ve onsuz; `#include <expected>` derleme denemesi |
| A.8 | UHD: biçim dönüştürme çevrimi (1.2), günlük thread'leri (2.4) | `uhd::convert::get_converter` ve kendi AVX2 çekirdeği, 2560'lık paketler, `rdtsc` ve gerçekleşen frekansla çevrim, CPU 2 ve 5; aygıtsız `multi_usrp::make` denemesi, `/proc/<pid>/task/*/stat` politika ve maskesi |
| A.9 | LDPC işçileri ve komşu yük (2.4) | Çözücü taslağı (`phy.md` 5.3), 14 CB, 6 işçi (CPU 0, 2, 6, 7, 10, 11), 8 yineleme, 800–1500 tekrar; CPU 8–9'da sırayla: boş, UDP + NAT iletimi, `g++` derlemesi, 256 KB – 32 MB adımlı okuma/yazma döngüsü |
| A.10 | CPU 8–9 yükü (2.4) | 100 s `/proc/*/stat` ve `/proc/stat`; 60 s CPU başına meşgul oran · `scaling_cur_freq` (P çevrimi × 1 – × 1,77); UPF: TUN ↔ UDP, 17 768 paket/s; NAT: ağ ad alanında veth + nftables `masquerade` |
| A.11 | RX uyanma zinciri (2.6) | CPU 4 (F95) → 5 (F90) → 2 (F80) ve 6 (F75), `Notifier` ile, 500 µs periyot, 120 000 örnek; aynı CPU'larda nice 19 `pause` döngüsü |
| A.12 | Ortak kütüphane arayüz taslakları (4.1–4.3, 4.10) | Bu belgedeki bildirimlerle derlenen gerçekleme; g++ 11.4 ve clang++ 14, `-Wall -Wextra -Wpedantic -Wshadow -Wconversion`; x86-64'te TSan (`setarch -R`) ve ASan/UBSan, aarch64'te `qemu-aarch64-static` |
| A.13 | Yapay USB + radyo yükünün LDPC'ye etkisi (2.4, 7.5) | CPU 4 (F95): 55,6 µs'de bir 7696 bayt yazma + `Notifier`; CPU 5 (F90): `sc12 ↔ sc16`, 2560 örnek, iki yön; LDPC taslağı CPU 0, 6, 7, 10, 11'de, `IT=8 GAP=0 N=1000`, iki koşu; frekans serbest, yalıtımsız. CPU 6–7 çevrimi, boş → × 1 → × 2 (46 satır): 435–437 → 444–445 → 454–485 bin |
| A.14 | aarch64, `fuzz` ve çekirdek ekleme işlevi (5, 6) | Örnek CMake projesi: `dev`, `aarch64-cross`, `fuzz` preset'leri; skaler, AVX2, VNNI ve NEON iç çarpım çekirdekleri aynı testte; bulandırma ikilisi 100 kez doğrudan, 100 kez `setarch -R` ile başlatıldı |
| A.15 | Temel türler (4) | Belgedeki `types.h`, `result.h`, `task.h` bildirimleriyle derlenen gerçekleme; g++ 11.4, clang++ 14, aarch64 (`qemu`), ASan/UBSan; `phy.md` Bölüm 6 yapıları bu türlerle derlendi. Çift bırakma `GSTACK_BUFFER_CHECK` 0 ve 1 ile, `ConfigNode` yaml-cpp ile, `SlotClock` 10 yıllık örnek sayısıyla sınandı. `std::complex<float>` çarpımı: `g++ -O3 -march=x86-64-v3 -fno-math-errno -S`, çıktıda `__mulsc3` çağrısı |
| A.16 | `radio-rx` döngüsü (1.3, 3.5) | Sanal zamanlı benzetim (Python): `receive` modeli ve 3.5'teki döngü; 20 ve 40 MHz; paket kaybı, gecikme, taşma, 1–3 geç `START`, `end_of_burst`'süz durma; ayrıca 3000 rastgele olay dizisi. Denetlenen: tik sırası ve tekliği, paket hizası, her slotun ya tam gelmesi ya kayıp bildirilmesi. Üst üste taşmalarda 27 dizi 6 slot sınırını aşıp "Yeniden başlatma"ya geçti |
