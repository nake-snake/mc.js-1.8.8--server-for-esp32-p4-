# -*- coding: utf-8 -*-
import io

sk = r'C:\esp32_test\sdkconfig'
with io.open(sk, 'r', encoding='utf-8') as f:
    lines = f.readlines()

def has(lines, key):
    for l in lines:
        if l.startswith(key + '='):
            return True
    return False

out = []
# 1) SPI 接口禁用
for l in lines:
    t = l.strip()
    if t == 'CONFIG_ESP_HOSTED_SPI_HOST_INTERFACE=y':
        out.append('# CONFIG_ESP_HOSTED_SPI_HOST_INTERFACE is not set\n')
    elif t == 'CONFIG_ESP_SPI_HOST_INTERFACE=y':
        out.append('# CONFIG_ESP_SPI_HOST_INTERFACE is not set\n')
    elif t == 'CONFIG_ESP_HOSTED_IDF_SLAVE_TARGET="invalid"':
        out.append('CONFIG_ESP_HOSTED_IDF_SLAVE_TARGET="esp32c6"\n')
    elif t == 'CONFIG_IDF_SLAVE_TARGET="invalid"':
        out.append('CONFIG_IDF_SLAVE_TARGET="esp32c6"\n')
    else:
        out.append(l)

# 2) 补 SLAVE_IDF_TARGET choice + SDIO 配置（若缺）
add = []
if not has(out, 'CONFIG_SLAVE_IDF_TARGET_ESP32C6'):
    add.append('CONFIG_SLAVE_IDF_TARGET_ESP32C6=y\n')
sdio_lines = [
    'CONFIG_ESP_HOSTED_PRIV_SDIO_OPTION=y',
    'CONFIG_ESP_HOSTED_SDIO_HOST_INTERFACE=y',
    'CONFIG_ESP_HOSTED_SDIO_RESET_ACTIVE_HIGH=y',
    'CONFIG_ESP_HOSTED_SDIO_OPTIMIZATION_RX_STREAMING_MODE=y',
    'CONFIG_ESP_HOSTED_SDIO_SLOT_1=y',
    'CONFIG_ESP_HOSTED_SDIO_SLOT=1',
    'CONFIG_ESP_HOSTED_SDIO_4_BIT_BUS=y',
    'CONFIG_ESP_HOSTED_SDIO_BUS_WIDTH=4',
    'CONFIG_ESP_HOSTED_SDIO_CLOCK_FREQ_KHZ=40000',
    'CONFIG_ESP_HOSTED_SDIO_CMD_GPIO_RANGE_MIN=19',
    'CONFIG_ESP_HOSTED_SDIO_CMD_GPIO_RANGE_MAX=19',
    'CONFIG_ESP_HOSTED_SDIO_CLK_GPIO_RANGE_MIN=18',
    'CONFIG_ESP_HOSTED_SDIO_CLK_GPIO_RANGE_MAX=18',
    'CONFIG_ESP_HOSTED_SDIO_D0_GPIO_RANGE_MIN=14',
    'CONFIG_ESP_HOSTED_SDIO_D0_GPIO_RANGE_MAX=14',
    'CONFIG_ESP_HOSTED_SDIO_D1_GPIO_RANGE_MIN=15',
    'CONFIG_ESP_HOSTED_SDIO_D1_GPIO_RANGE_MAX=15',
    'CONFIG_ESP_HOSTED_SDIO_D2_GPIO_RANGE_MIN=16',
    'CONFIG_ESP_HOSTED_SDIO_D2_GPIO_RANGE_MAX=16',
    'CONFIG_ESP_HOSTED_SDIO_D3_GPIO_RANGE_MIN=17',
    'CONFIG_ESP_HOSTED_SDIO_D3_GPIO_RANGE_MAX=17',
    'CONFIG_ESP_HOSTED_SDIO_RESET_SLAVE_GPIO_MIN=54',
    'CONFIG_ESP_HOSTED_SDIO_RESET_SLAVE_GPIO_MAX=54',
    'CONFIG_ESP_HOSTED_SDIO_GPIO_RESET_SLAVE=54',
    'CONFIG_ESP_HOSTED_SDIO_PIN_CMD=19',
    'CONFIG_ESP_HOSTED_SDIO_PIN_CLK=18',
    'CONFIG_ESP_HOSTED_SDIO_PIN_D0=14',
    'CONFIG_ESP_HOSTED_SDIO_PIN_D2=16',
    'CONFIG_ESP_HOSTED_SDIO_PIN_D3=17',
    'CONFIG_ESP_HOSTED_SDIO_PIN_D1=15',
    'CONFIG_ESP_HOSTED_SDIO_TX_Q_SIZE=20',
    'CONFIG_ESP_HOSTED_SDIO_RX_Q_SIZE=20',
    'CONFIG_ESP_HOSTED_GPIO_SLAVE_RESET_SLAVE=54',
]
for s in sdio_lines:
    key = s.split('=')[0]
    if not has(out, key):
        add.append(s + '\n')

# 插入到 ESP_HOSTED_ENABLED 段附近
if add:
    for i, l in enumerate(out):
        if l.startswith('CONFIG_ESP_HOSTED_ENABLED'):
            out = out[:i+1] + add + out[i+1:]
            break
    else:
        out += add

with io.open(sk, 'w', encoding='utf-8') as f:
    f.writelines(out)
print('added lines:', len(add))
for a in add:
    print('  ', a.strip())
