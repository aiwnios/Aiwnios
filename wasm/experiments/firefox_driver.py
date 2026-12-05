#!/usr/bin/env python3
"""Wait for an AIWN browser harness result, print it, and capture Firefox.

Run with the isolated venv and Xvfb only, e.g.:
  XDG_CACHE_HOME=/tmp/opencode/selenium-cache DISPLAY=:99 \
    /tmp/opencode/wasm-browser-venv/bin/python wasm/firefox_driver.py \
    http://127.0.0.1:8113/yield.html wasm/evidence/yield-firefox.png
"""
import os
from pathlib import Path
import sys

from selenium import webdriver
from selenium.webdriver.support.ui import WebDriverWait

if os.environ.get("DISPLAY") != ":99":
    raise SystemExit("Firefox harness requires DISPLAY=:99 (never :0)")
if len(sys.argv) != 3:
    raise SystemExit("usage: firefox_driver.py URL SCREENSHOT")

options = webdriver.FirefoxOptions()
options.add_argument("-headless")
driver = webdriver.Firefox(options=options)
try:
    driver.set_window_size(1280, 1024)
    driver.get(sys.argv[1])
    WebDriverWait(driver, 30).until(
        lambda d: "RESULT:" in d.find_element("id", "out").text
    )
    text = driver.find_element("id", "out").text
    print(text)
    Path(sys.argv[2]).parent.mkdir(parents=True, exist_ok=True)
    if not driver.save_screenshot(sys.argv[2]):
        raise RuntimeError("Firefox save_screenshot failed")
    if "RESULT: OK" not in text:
        raise SystemExit(1)
finally:
    driver.quit()
