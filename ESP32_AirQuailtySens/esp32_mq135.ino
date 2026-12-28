#include <WiFi.h>
#include <HTTPClient.h>
#include <esp_wifi.h>

// ==========================================
// 1. WI-FI VE THINGSPEAK AYARLARI
// ==========================================
const char* ssid     = "HOTSPOT_ADINIZ";
const char* password = "HOTSPOT_SIFRENIZ";
String channelID     = "THINGSPEAK_CHANNEL_ID";     // Kanal sayfasındaki sayısal ID
String writeAPIKey   = "THINGSPEAK_WRITE_API_KEY";

// ==========================================
// 2. PIN TANIMLAMALARI (NodeMCU ESP-32S)
// ==========================================
#define MQ135_PIN   34   // ADC1 pini (Wi-Fi ile çakışmaz)
#define LED_YESIL   25   // İyi hava (800 ppm altı)
#define LED_SARI    26   // Orta hava (800 - 1200 ppm)
#define LED_KIRMIZI 27   // Kötü hava (1200 ppm üzeri)
#define LED_DURUM   2    // Kart üzerindeki dahili mavi LED

// Dahili mavi LED ters mantıkla (Active-Low) çalışır.
// Bağlıyken sönük kalırsa LOW ve HIGH yerlerini değiştir.
#define LED_ACIK    LOW
#define LED_KAPALI  HIGH

// ==========================================
// 3. GERİLİM BÖLÜCÜ VE SENSÖR SABİTLERİ
// ==========================================
const float R1_OHM        = 10000.0; // MQ-135 AO -> IO34 arası (10 kOhm)
const float R2_OHM        = 10000.0; // IO34 -> GND arası (10 kOhm)
const float DIVIDER_RATIO = (R1_OHM + R2_OHM) / R2_OHM; // 2.0

const float RL = 1.0;    // 102 (1 kOhm) yük direnci
float R0       = 14.3;   // Temiz havada Field 2'de sabitlenen değeri buraya yaz

// ==========================================
// 4. ZAMANLAYICI VE TOPLU VERİ TAMPONU
// ==========================================
const unsigned long okumaAraligi = 1000;   // 1 saniyede bir ölçüm ve LED güncellemesi
const unsigned long bulutAraligi = 16000;  // 16 saniyede bir toplu gönderim

const int MAX_KAYIT = 60;                  // Bağlantı koparsa son 60 sn verisini tutar
float co2Tampon[MAX_KAYIT];
float r0Tampon[MAX_KAYIT];
unsigned int deltaTampon[MAX_KAYIT];
int kayitSayisi = 0;

unsigned long sonOkumaZamani = 0;
unsigned long sonKayitZamani = 0;
unsigned long sonBulutZamani = 0;

void setup() {
  setCpuFrequencyMhz(80);
  Serial.begin(115200);
  delay(200);

  analogReadResolution(12);
  analogSetPinAttenuation(MQ135_PIN, ADC_11db);

  pinMode(LED_YESIL, OUTPUT);
  pinMode(LED_SARI, OUTPUT);
  pinMode(LED_KIRMIZI, OUTPUT);
  pinMode(LED_DURUM, OUTPUT);

  // Açılış LED testi
  digitalWrite(LED_YESIL, HIGH);
  digitalWrite(LED_SARI, HIGH);
  digitalWrite(LED_KIRMIZI, HIGH);
  digitalWrite(LED_DURUM, LED_ACIK);
  delay(500);
  durumLedleriniKapat();
  digitalWrite(LED_DURUM, LED_KAPALI);

  // Kararlı ve düşük tüketimli Wi-Fi bağlantısı
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(true, true);
  delay(200);

  WiFi.begin(ssid, password);
  WiFi.setTxPower(WIFI_POWER_11dBm);
  WiFi.setSleep(WIFI_PS_MAX_MODEM);

  Serial.print("Wi-Fi baglaniyor");
  bool ledDurumu = false;
  while (WiFi.status() != WL_CONNECTED) {
    ledDurumu = !ledDurumu;
    digitalWrite(LED_DURUM, ledDurumu ? LED_ACIK : LED_KAPALI);
    delay(300);
    Serial.print(".");
  }

  digitalWrite(LED_DURUM, LED_ACIK);
  Serial.println("\nWi-Fi baglandi!");

  unsigned long simdi = millis();
  sonOkumaZamani = simdi;
  sonBulutZamani = simdi;
}

void loop() {
  unsigned long simdi = millis();

  // 1. Görev: Her 1 saniyede bir ölç, LED'leri güncelle ve tampona kaydet
  if (simdi - sonOkumaZamani >= okumaAraligi) {
    sonOkumaZamani = simdi;

    float anlikCO2 = 400.0;
    float anlikOnerilenR0 = R0;
    sensorOku(anlikCO2, anlikOnerilenR0);

    havaLedleriniGuncelle(anlikCO2);
    tamponaEkle(anlikCO2, anlikOnerilenR0, simdi);

    digitalWrite(LED_DURUM, (WiFi.status() == WL_CONNECTED) ? LED_ACIK : LED_KAPALI);
  }

  // 2. Görev: 16 saniye dolduğunda biriken tüm ölçümleri tek JSON paketiyle gönder
  if (simdi - sonBulutZamani >= bulutAraligi) {
    if (kayitSayisi > 0) {
      topluBulutaGonder();
    }
    sonBulutZamani = millis();
  }

  delay(10);
}

void sensorOku(float &ppmOut, float &onerilenR0Out) {
  long toplamMv = 0;
  const int ornekSayisi = 10;

  for (int i = 0; i < ornekSayisi; i++) {
    toplamMv += analogReadMilliVolts(MQ135_PIN);
    delay(2);
  }

  float pinVoltaj    = (toplamMv / (float)ornekSayisi) / 1000.0;
  float sensorVoltaj = pinVoltaj * DIVIDER_RATIO;

  if (sensorVoltaj <= 0.05) {
    ppmOut = 400.0;
    onerilenR0Out = R0;
    return;
  }
  if (sensorVoltaj >= 4.95) {
    ppmOut = 5000.0;
    onerilenR0Out = R0;
    return;
  }

  float Rs      = ((5.0 - sensorVoltaj) / sensorVoltaj) * RL;
  onerilenR0Out = Rs * 1.59; // Temiz hava (420 ppm) için referans R0
  float oran    = Rs / R0;
  ppmOut        = constrain(116.6020682 * pow(oran, -2.769034857), 350.0, 5000.0);

  Serial.print("V_sensor: ");
  Serial.print(sensorVoltaj, 2);
  Serial.print(" V | Rs: ");
  Serial.print(Rs, 2);
  Serial.print(" kOhm | Onerilen_R0: ");
  Serial.print(onerilenR0Out, 2);
  Serial.print(" | CO2: ");
  Serial.print(ppmOut, 1);
  Serial.println(" ppm");
}

void tamponaEkle(float ppm, float onerilenR0, unsigned long simdi) {
  unsigned int gecenSn = 0;

  if (kayitSayisi == 0) {
    // ThingSpeak kuralı: yalnızca ilk kaydın delta_t değeri 0 olabilir
    gecenSn = 0;
  } else {
    unsigned long fark = (simdi - sonKayitZamani + 500) / 1000;
    gecenSn = (fark < 1) ? 1 : (unsigned int)fark;
  }

  // Wi-Fi geçici kopup tampon dolarsa en eski kaydı at
  if (kayitSayisi >= MAX_KAYIT) {
    for (int i = 0; i < MAX_KAYIT - 1; i++) {
      co2Tampon[i]   = co2Tampon[i + 1];
      r0Tampon[i]    = r0Tampon[i + 1];
      deltaTampon[i] = deltaTampon[i + 1];
    }
    deltaTampon[0] = 0;
    kayitSayisi = MAX_KAYIT - 1;
  }

  co2Tampon[kayitSayisi]   = ppm;
  r0Tampon[kayitSayisi]    = onerilenR0;
  deltaTampon[kayitSayisi] = gecenSn;
  kayitSayisi++;
  sonKayitZamani = simdi;
}

void havaLedleriniGuncelle(float ppm) {
  durumLedleriniKapat();

  if (ppm < 800.0) {
    digitalWrite(LED_YESIL, HIGH);
  } else if (ppm <= 1200.0) {
    digitalWrite(LED_SARI, HIGH);
  } else {
    digitalWrite(LED_KIRMIZI, HIGH);
  }
}

void durumLedleriniKapat() {
  digitalWrite(LED_YESIL, LOW);
  digitalWrite(LED_SARI, LOW);
  digitalWrite(LED_KIRMIZI, LOW);
}

void topluBulutaGonder() {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("-> Wi-Fi koptu, veriler tamponda bekletiliyor...");
    digitalWrite(LED_DURUM, LED_KAPALI);
    WiFi.reconnect();
    return;
  }

  String payload;
  payload.reserve(80 + kayitSayisi * 56);
  payload = "{\"write_api_key\":\"" + writeAPIKey + "\",\"updates\":[";

  for (int i = 0; i < kayitSayisi; i++) {
    if (i > 0) payload += ",";
    payload += "{\"delta_t\":";
    payload += String(deltaTampon[i]);
    payload += ",\"field1\":";
    payload += String(co2Tampon[i], 1);
    payload += ",\"field2\":";
    payload += String(r0Tampon[i], 2);
    payload += "}";
  }
  payload += "]}";

  String url = "http://api.thingspeak.com/channels/" + channelID + "/bulk_update.json";

  HTTPClient http;
  http.setTimeout(6000);
  http.begin(url);
  http.addHeader("Content-Type", "application/json");

  int httpKodu = http.POST(payload);

  if (httpKodu == 202 || httpKodu == 200) {
    Serial.print("-> Toplu veri kabul edildi (");
    Serial.print(kayitSayisi);
    Serial.print(" olcum) | Yanit: ");
    Serial.println(http.getString());

    kayitSayisi = 0;

    // Gönderim onayı: dahili mavi LED anlık kırpar
    digitalWrite(LED_DURUM, LED_KAPALI);
    delay(120);
    digitalWrite(LED_DURUM, LED_ACIK);
  } else {
    Serial.print("-> Toplu gonderim hatasi, HTTP Kodu: ");
    Serial.print(httpKodu);
    Serial.print(" | Yanit: ");
    Serial.println(http.getString());
  }

  http.end();
}