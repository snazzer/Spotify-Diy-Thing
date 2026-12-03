#include "spotifyDisplay.h"

#include "touchScreen.h"

#include <TFT_eSPI.h>
// A library for checking if the reset button has been pressed twice
// Can be used to enable config mode
// Can be installed from the library manager (Search for "ESP_DoubleResetDetector")
// https://github.com/khoih-prog/ESP_DoubleResetDetector

#include <JPEGDEC.h>
// Library for decoding Jpegs from the API responses
//
// Can be installed from the library manager (Search for "JPEGDEC")
// https://github.com/bitbank2/JPEGDEC

#include "albumArt.h"

// -------------------------------
// Putting this stuff outside the class because
// I can't easily pass member functions in as callbacks for jpegdec

// -------------------------------

TFT_eSPI tft = TFT_eSPI();
JPEGDEC jpeg;

const char *ALBUM_ART = "/album.jpg";

// This next function will be called during decoding of the jpeg file to
// render each block to the Matrix.  If you use a different display
// you will need to adapt this function to suit.
unsigned long lastJPEGDrawMs = 0;

int JPEGDraw(JPEGDRAW *pDraw)
{
  // Stop further decoding as image is running off bottom of screen
  if (pDraw->y >= tft.height())
    return 0;

  // Surface stalls between decoded blocks (slow flash reads, progressive scans)
  unsigned long now = millis();
  if (lastJPEGDrawMs != 0 && now - lastJPEGDrawMs > 100)
  {
    Serial.print("JPEG draw gap: ");
    Serial.print(now - lastJPEGDrawMs);
    Serial.print(" ms before y=");
    Serial.println(pDraw->y);
  }
  lastJPEGDrawMs = now;

  tft.pushImage(pDraw->x, pDraw->y, pDraw->iWidth, pDraw->iHeight, pDraw->pPixels);
  return 1;
}

fs::File myfile;
// Exact byte count of the JPEG most recently written to ALBUM_ART. SPIFFS can
// report a stale file size right after rewrites, which made JPEGDEC read past
// the end of the new image and fail.
size_t albumArtFileSize = 0;

void *myOpen(const char *filename, int32_t *size)
{
  myfile = SPIFFS.open(filename);
  if (!myfile)
  {
    *size = 0;
    return NULL;
  }
  if (albumArtFileSize > 0)
  {
    *size = albumArtFileSize;
  }
  else
  {
    myfile.seek(0, fs::SeekEnd);
    *size = myfile.position();
    myfile.seek(0, fs::SeekSet);
  }
  return &myfile;
}
void myClose(void *handle)
{
  if (myfile)
    myfile.close();
}
int32_t myRead(JPEGFILE *handle, uint8_t *buffer, int32_t length)
{
  if (!myfile)
    return 0;
  return myfile.read(buffer, length);
}
int32_t mySeek(JPEGFILE *handle, int32_t position)
{
  if (!myfile)
    return 0;
  return myfile.seek(position);
}

class CheapYellowDisplay : public SpotifyDisplay
{
public:
  void displaySetup(SpotifyArduino *spotifyObj)
  {

    spotify_display = spotifyObj;

    touchSetup(spotifyObj);

    Serial.println("cyd display setup");
    setWidth(320);
    setHeight(240);

    setImageHeight(150);
    setImageWidth(150);

    // Start the tft display and set it to black
    tft.init();
    tft.setRotation(1);
    tft.fillScreen(TFT_BLACK);
  }

  void showDefaultScreen()
  {
    tft.fillScreen(TFT_BLACK);

    drawTouchButtons(false, false);
  }

  void displayTrackProgress(long progress, long duration)
  {

    //  Serial.print("Elapsed time of song (ms): ");
    //  Serial.print(progress);
    //  Serial.print(" of ");
    //  Serial.println(duration);
    //  Serial.println();

    float percentage = ((float)progress / (float)duration) * 100;
    int clampedPercentage = (int)percentage;
    // Serial.println(clampedPercentage);
    int barXWidth = map(clampedPercentage, 0, 100, 0, screenWidth - 40);
    // Serial.println(barXWidth);

    int progressStartY = 150 + 5;

    // Draw outer Rectangle, in theory we only need to do this once!
    tft.drawRect(19, progressStartY, screenWidth - 38, 20, TFT_WHITE);

    // Draw the white portion of the filled bar
    tft.fillRect(20, progressStartY + 1, barXWidth, 18, TFT_WHITE);

    // Fill whats left black
    tft.fillRect(20 + barXWidth, progressStartY + 1, (screenWidth - 20) - (20 + barXWidth), 18, TFT_BLACK);
  }

  void printCurrentlyPlayingToScreen(CurrentlyPlaying currentlyPlaying)
  {
    // Clear the text
    int textStartY = 150 + 30;
    tft.fillRect(0, textStartY, screenWidth, screenHeight - textStartY, TFT_BLACK);

    tft.drawCentreString(currentlyPlaying.trackName, screenCenterX, textStartY, 2);
    tft.drawCentreString(currentlyPlaying.artists[0].artistName, screenCenterX, textStartY + 18, 2);
    tft.drawCentreString(currentlyPlaying.albumName, screenCenterX, textStartY + 36, 2);
  }

  void checkForInput()
  {
    if (millis() > touchScreenCoolDownTime && handleTouched())
    {
      drawTouchButtons(previousTrackStatus, nextTrackStatus);
      if (previousTrackStatus)
      {
        spotify_display->previousTrack();
      }
      else if (nextTrackStatus)
      {
        spotify_display->nextTrack();
      }
      else if (pausePlayStatus)
      {
        bool startPlaying = !playbackIsPlaying;
        // Give the same instant visual feedback the prev/next buttons get:
        // their green circle is drawn before the blocking API call, so draw
        // the play overlay (or remove it) before calling Spotify too.
        setPlaybackState(startPlaying);
        if (startPlaying)
        {
          spotify_display->play();
        }
        else
        {
          spotify_display->pause();
          songStartMillis = 0;
        }
      }
      drawTouchButtons(false, false);
      requestDueTime = 0;                                               // Some button has been pressed and acted on, it surely impacts the status so force a refresh
      touchScreenCoolDownTime = millis() + touchScreenCoolDownInterval; // Cool the touch off
    }
  }

  void setPlaybackState(bool playing)
  {
    if (playing == playbackIsPlaying)
      return;

    playbackIsPlaying = playing;
    drawPlaybackOverlay();
  }

  // Image Related
  void clearImage()
  {
    int imagePosition = screenCenterX - (imageWidth / 2);
    tft.fillRect(imagePosition, 0, imageWidth, imageHeight, TFT_BLACK);
  }

  boolean processImageInfo(CurrentlyPlaying currentlyPlaying)
  {
    int imageIndex = currentlyPlaying.numImages >= 2 ? currentlyPlaying.numImages - 2 : 0;
    SpotifyImage currentlyPlayingMedImage = currentlyPlaying.albumImages[imageIndex];
    if (!albumDisplayed || !isSameAlbum(currentlyPlayingMedImage.url))
    {
      // We have a differenent album than we currently have displayed
      albumDisplayed = false;
      Serial.print("album art: ");
      Serial.print(currentlyPlayingMedImage.width);
      Serial.print("x");
      Serial.print(currentlyPlayingMedImage.height);
      Serial.print(" numImages=");
      Serial.print(currentlyPlaying.numImages);
      Serial.print(" urlLen=");
      Serial.println(strlen(currentlyPlayingMedImage.url));
      setImageHeight(currentlyPlayingMedImage.height / 2); // medium image is 300, we are going to scale it to half
      setImageWidth(currentlyPlayingMedImage.width / 2);
      setAlbumArtUrl(currentlyPlayingMedImage.url);
      return true;
    }

    return false;
  }

  int displayImage()
  {
    int imageStatus = displayImageUsingFile(_albumArtUrl);
    Serial.print("imageStatus: ");
    Serial.println(imageStatus);
    if (imageStatus == 1)
    {
      albumDisplayed = true;
      // Keep the overlay visible if the new track started while paused.
      if (!playbackIsPlaying)
        drawPlaybackOverlay();
      return imageStatus;
    }

    return imageStatus;
  }

  // NFC tag messages
  void markDisplayAsTagRead()
  {
    int imagePosition = screenCenterX - (imageWidth / 2);
    tft.drawRect(imagePosition, 0, imageWidth, imageHeight, TFT_BLUE);
    tft.drawRect(imagePosition + 2, 2, imageWidth - 4, imageHeight - 4, TFT_RED);
  }
  void markDisplayAsTagWritten()
  {
    int imagePosition = screenCenterX - (imageWidth / 2);
    tft.drawRect(imagePosition, 0, imageWidth, imageHeight, TFT_RED);
    tft.drawRect(imagePosition + 2, 2, imageWidth - 4, imageHeight - 4, TFT_GREEN);
  }

  void drawWifiManagerMessage(WiFiManager *myWiFiManager)
  {
    Serial.println("Entered Conf Mode");
    tft.fillScreen(TFT_BLACK);
    tft.setTextColor(TFT_WHITE, TFT_BLACK);
    tft.drawCentreString("Entered Conf Mode:", screenCenterX, 5, 2);
    tft.drawString("Connect to the following WIFI AP:", 5, 28, 2);
    tft.setTextColor(TFT_BLUE, TFT_BLACK);
    tft.drawString(myWiFiManager->getConfigPortalSSID(), 20, 48, 2);
    tft.setTextColor(TFT_WHITE, TFT_BLACK);
    tft.drawString("Password:", 5, 64, 2);
    tft.setTextColor(TFT_BLUE, TFT_BLACK);
    tft.drawString("thing123", 20, 82, 2);
    tft.setTextColor(TFT_WHITE, TFT_BLACK);

    tft.drawString("If it doesn't AutoConnect, use this IP:", 5, 110, 2);
    tft.setTextColor(TFT_BLUE, TFT_BLACK);
    tft.drawString(WiFi.softAPIP().toString(), 20, 128, 2);
    tft.setTextColor(TFT_WHITE, TFT_BLACK);
  }

  void drawRefreshTokenMessage()
  {
    Serial.println("Refresh Token Mode");
    tft.fillScreen(TFT_BLACK);
    tft.setTextColor(TFT_WHITE, TFT_BLACK);
    tft.drawCentreString("Refresh Token Mode:", screenCenterX, 5, 2);
    tft.drawString("You need to authorize this device to use", 5, 28, 2);
    tft.drawString("your spotify account.", 5, 46, 2);

    tft.drawString("Visit the following address and follow", 5, 82, 2);
    tft.drawString("the instrucitons:", 5, 100, 2);
    tft.setTextColor(TFT_BLUE, TFT_BLACK);
    tft.drawString(WiFi.localIP().toString(), 10, 128, 2);
    tft.setTextColor(TFT_WHITE, TFT_BLACK);
  }

private:
  unsigned long touchScreenCoolDownInterval = 200; // How long after a touch press do we accept another (0.2 seconds). There is also an APi request inbetween
  unsigned long touchScreenCoolDownTime;           // time when cool down has expired

  bool playbackIsPlaying = true;    // last known playback state
  bool playOverlayVisible = false;  // play button currently drawn over the art
  uint8_t *currentImageData = NULL; // retained JPEG buffer, used to repaint after the overlay is removed
  size_t currentImageSize = 0;

  // Draws a play button over the album art while paused, and repaints the art
  // underneath it when playback resumes.
  void drawPlaybackOverlay()
  {
    if (!albumDisplayed)
      return;

    int centerX = screenCenterX;
    int centerY = imageHeight / 2;

    if (playbackIsPlaying)
    {
      if (!playOverlayVisible)
        return;

      if (currentImageData != NULL)
        drawImageFromRam(currentImageData, currentImageSize);
      else
        drawImagefromFile(ALBUM_ART);
      playOverlayVisible = false;
      return;
    }

    tft.fillCircle(centerX, centerY, 28, TFT_BLACK);
    tft.drawCircle(centerX, centerY, 28, TFT_WHITE);
    tft.fillTriangle(centerX - 9, centerY - 14, centerX - 9, centerY + 14,
                     centerX + 15, centerY, TFT_WHITE);
    playOverlayVisible = true;
  }

  int displayImageUsingFile(char *albumArtUrl)
  {
    unsigned long downloadStart = millis();
    unsigned long connectMs = 0;
    size_t downloadedBytes = 0;
    uint8_t *imageData = NULL;

    bool gotImage = AlbumArt::downloadToRam(albumArtUrl, &imageData, downloadedBytes, connectMs);
    unsigned long downloadMs = millis() - downloadStart;

    if (gotImage)
    {
      Serial.printf("image download: ok in %lu ms, %u bytes (ram)\n",
                    downloadMs, (unsigned)downloadedBytes);
      int status = drawImageFromRam(imageData, downloadedBytes);

      if (status == 1)
      {
        if (currentImageData != NULL)
          free(currentImageData);
        currentImageData = imageData;
        currentImageSize = downloadedBytes;
        playOverlayVisible = false;
      }
      else
      {
        free(imageData);
      }

      return status;
    }

    // Fall back to SPIFFS if the image could not be held in memory.
    Serial.printf("image download: RAM failed after %lu ms, using file\n", downloadMs);
    fs::File f = SPIFFS.open(ALBUM_ART, "w");
    if (!f)
    {
      Serial.println("file open failed");
      return -1;
    }

    downloadStart = millis();
    gotImage = AlbumArt::download(albumArtUrl, f, connectMs, downloadedBytes);
    downloadMs = millis() - downloadStart;
    f.close();

    if (gotImage)
    {
      albumArtFileSize = downloadedBytes;
      // The file path does not keep a RAM copy, so drop the previous one to
      // make sure a later repaint reads this image instead.
      if (currentImageData != NULL)
      {
        free(currentImageData);
        currentImageData = NULL;
        currentImageSize = 0;
      }
      playOverlayVisible = false;
    }

    Serial.printf("image download: %s in %lu ms, %u bytes (file)\n",
                  gotImage ? "ok" : "FAILED", downloadMs, (unsigned)downloadedBytes);

    if (gotImage)
    {
      return drawImagefromFile(ALBUM_ART);
    }
    else
    {
      return -2;
    }
  }

  int drawImageFromRam(uint8_t *imageData, size_t imageSize)
  {
    unsigned long lTime = millis();
    lastJPEGDrawMs = 0;
    if (!jpeg.openRAM(imageData, (int)imageSize, JPEGDraw))
    {
      Serial.println("jpeg openRAM failed");
      return 0;
    }
    jpeg.setPixelType(1);
    int imagePosition = screenCenterX - (imageWidth / 2);
    // decode will return 1 on sucess and 0 on a failure
    int decodeStatus = jpeg.decode(imagePosition, 0, JPEG_SCALE_HALF);
    jpeg.close();
    Serial.print("Time taken to decode and display Image (ms): ");
    Serial.println(millis() - lTime);

    return decodeStatus;
  }

  int drawImagefromFile(const char *imageFileUri)
  {
    unsigned long lTime = millis();
    lastJPEGDrawMs = 0;
    jpeg.open((const char *)imageFileUri, myOpen, myClose, myRead, mySeek, JPEGDraw);
    jpeg.setPixelType(1);
    int imagePosition = screenCenterX - (imageWidth / 2);
    // decode will return 1 on sucess and 0 on a failure
    int decodeStatus = jpeg.decode(imagePosition, 0, JPEG_SCALE_HALF);
    // jpeg.decode(45, 0, 0);
    jpeg.close();
    Serial.print("Time taken to decode and display Image (ms): ");
    Serial.println(millis() - lTime);

    return decodeStatus;
  }

  void drawTouchButtons(bool backStatus, bool forwardStatus)
  {

    int buttonCenterY = 75;
    int leftButtonCenterX = 40;
    int rightButtonCenterX = screenWidth - leftButtonCenterX;

    // Draw back Button
    tft.fillCircle(leftButtonCenterX, buttonCenterY, 16, TFT_BLACK);
    tft.drawCircle(leftButtonCenterX, buttonCenterY, 16, TFT_WHITE);
    if (backStatus)
    {
      tft.fillCircle(leftButtonCenterX, buttonCenterY, 15, TFT_GREEN);
    }
    else
    {
      tft.drawCircle(leftButtonCenterX, buttonCenterY, 15, TFT_WHITE);
    }

    tft.fillTriangle(leftButtonCenterX - 4, buttonCenterY, leftButtonCenterX + 6, buttonCenterY - 10, leftButtonCenterX + 6, buttonCenterY + 10, TFT_WHITE);
    tft.drawRect(leftButtonCenterX - 6, buttonCenterY - 10, 2, 20, TFT_WHITE);

    // Draw forward Button
    tft.fillCircle(rightButtonCenterX, buttonCenterY, 16, TFT_BLACK);
    tft.drawCircle(rightButtonCenterX, buttonCenterY, 16, TFT_WHITE);
    if (forwardStatus)
    {
      tft.fillCircle(rightButtonCenterX, buttonCenterY, 15, TFT_GREEN);
    }
    else
    {
      tft.drawCircle(rightButtonCenterX, buttonCenterY, 15, TFT_WHITE);
    }

    tft.fillTriangle(rightButtonCenterX + 4, buttonCenterY, rightButtonCenterX - 6, buttonCenterY - 10, rightButtonCenterX - 6, buttonCenterY + 10, TFT_WHITE);
    tft.drawRect(rightButtonCenterX + 6, buttonCenterY - 10, 2, 20, TFT_WHITE);
  }
};
