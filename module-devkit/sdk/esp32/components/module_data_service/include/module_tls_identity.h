#pragma once

// 模块数据面的自签身份（pbr-v2 §0.8.1：LAN 必须指纹固定）。
//
// 用的是仓库里为 module 80 预置的那份身份
// （pi_terminal/.desktop/tls/80/cert.pem，CN=80，2027-11 到期），
// 不用临时自签证书：Pi 端 onEncrypted() 比对完指纹后还要校验
// CN == module_id，CN 不是 "80" 会在握手成功之后被拒。
//
// 指纹通过 module_config 的 pin_sha256 上报，Pi 侧首次登记（TOFU）。
//
// 生产化替换点：改成每台模块首次启动时在 NVS 里生成密钥对并自签证书
// （CN 设为自身 module_id），只上报公钥指纹；私钥不再随固件分发。
#define MODULE_TLS_PIN_SHA256 \
    "060703bc9deeeceae96a688f043dc22041706b822e31a001b28af2a678391889"

static const char kModuleTlsCertPem[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIC+zCCAeOgAwIBAgIUNRKJBf4zpJHim5VjTW/ROl3QIlgwDQYJKoZIhvcNAQEL\n"
    "BQAwDTELMAkGA1UEAwwCODAwHhcNMjYxMTExMDgwMjU2WhcNMjcxMTExMDgwMjU2\n"
    "WjANMQswCQYDVQQDDAI4MDCCASIwDQYJKoZIhvcNAQEBBQADggEPADCCAQoCggEB\n"
    "ALxhOOsD/KF4hfSJlWA+qy58LWcPVH/kQMs2u/fjBbPhyj1TpfGpsVsxryDPErK+\n"
    "1Tzr8qjVPPnPBHpc/IfAGZsYgwXUhWvLX/ePFyyFJMQF9T4o2YO5OjbKoaGkJkeo\n"
    "zcmckJZaiFFM/IHPytpRrl1fcqp3CO0g65QVWAFJSxV7A9ziDM3pivtO+xHaYvkD\n"
    "i/+oR66ejAAtio37sG8rZ/f62i7FFsOAYiq6ksHbOUJbkj8TtYrcq/IFRHtP6fC0\n"
    "8e4PWG3QTmHFcyxMyuhRK13nfNflZR2j1hcS75asMan+UtzQIVWN5cgnEKsLtgcc\n"
    "5V1PZqF47GCqoAwKPpbyAAMCAwEAAaNTMFEwHQYDVR0OBBYEFJLpfDL2gedcRr0H\n"
    "AaDYxFWXsfEdMB8GA1UdIwQYMBaAFJLpfDL2gedcRr0HAaDYxFWXsfEdMA8GA1Ud\n"
    "EwEB/wQFMAMBAf8wDQYJKoZIhvcNAQELBQADggEBACs0Tg4RHMn/+ZgaGcICFIN7\n"
    "roeND9KPynlaWXu+pQIa8iOVzkxaC1g9PgIsrHRQzaB3dhiSOJoPUeXj3MJaTCzS\n"
    "knhXZSoZCjcPcip+/wY+pyMQOGH/KKN3Ro09BWp0P9Vd63WC6zZFfjoN24rEpBwo\n"
    "SHkQN40ciSejoF+RXNxQ2shUPmmdFrGqUOBq8PX+WAOX06vba1XLVBG3xaZcHcZM\n"
    "V4NQRlO/7c1Hx6/WyZaQAzXBlXx7wo6e5GYH7Ptn18LYLeBo0ifSj/MMrI2JuOYF\n"
    "/ut6BbynxW79sMTRIDzXEEki6LYc3pYjWy03erNu/XbtctC8IzWXjWxF3OwtHJ8=\n"
    "-----END CERTIFICATE-----\n";

static const char kModuleTlsKeyPem[] =
    "-----BEGIN PRIVATE KEY-----\n"
    "MIIEvgIBADANBgkqhkiG9w0BAQEFAASCBKgwggSkAgEAAoIBAQC8YTjrA/yheIX0\n"
    "iZVgPqsufC1nD1R/5EDLNrv34wWz4co9U6XxqbFbMa8gzxKyvtU86/Ko1Tz5zwR6\n"
    "XPyHwBmbGIMF1IVry1/3jxcshSTEBfU+KNmDuTo2yqGhpCZHqM3JnJCWWohRTPyB\n"
    "z8raUa5dX3KqdwjtIOuUFVgBSUsVewPc4gzN6Yr7TvsR2mL5A4v/qEeunowALYqN\n"
    "+7BvK2f3+touxRbDgGIqupLB2zlCW5I/E7WK3KvyBUR7T+nwtPHuD1ht0E5hxXMs\n"
    "TMroUStd53zX5WUdo9YXEu+WrDGp/lLc0CFVjeXIJxCrC7YHHOVdT2aheOxgqqAM\n"
    "Cj6W8gADAgMBAAECggEAD4gmlL396ORSiyCC5+4S2CDV737klSzhKMApDF2z/Spb\n"
    "LeZFMuEuZdn5Wgeov4MbesvrdH8saV5nvJ0JFzpAAjkpqGPm4kXg8jziiMGrj9v7\n"
    "5fWhRYqSoazgWb76hwMEgKB/jV4GikmCMkPLMmf0q+8wOZzZ6A9ETS/bUzPTVIBt\n"
    "Ou1bVu2UVQyjmsUFDf4ueaLu4kFPn5OoT4SsdUhoC40mRdfTf1sJ6lIh/93ZdfXz\n"
    "848tWc1uLAGJRCRK5mpcMPjkTFQZmDQalxQVdkyuKXnUlcoZWLeYDd4L7o3NqlHL\n"
    "z8A0lu4Vgkaw8nCoynVulnoJD+Zp1cyBRpGdgQwrKQKBgQDrVaZ8VaW2EHJNqzj+\n"
    "1hhVZRHoMj14+tfl+MbOaW5+zxB1JgsBr5kighaCsIBwbL0HZZDOwY4KGBNgUXn3\n"
    "xvqetpa9Iy5+V5nU0zGNugFzERGZn42L+lars/mLP5TgQ9HppctZ+EyUM2776Ndz\n"
    "31eGJjL0IIo3tlXhGEi20n8qWwKBgQDM7AXBZXvjw5B9AoqQXKjpPw9ZMxQFmEik\n"
    "sWV+FVTPAogAaAU6tb2LWYT9/l0dOKoVMGTkg2O3UOXeTdDHp/+DgGFCwfqTmKuL\n"
    "oCnIHlzGJoITRy/hJzyMFGbWs+oiRvQ9XZUelA/QG2bLuKEGPe7G50yall8elvAX\n"
    "MBJZ/mfheQKBgQDZKFkPpIzce0KurxBR/8fGjRRAGpQlHfu5x53UfO+sbnB2WZuQ\n"
    "e7QoZrhU8oAivgSUXcGJOIxUfjDrEWQmI2PCryRb9aoChd16yUORz5Fk19xQ0S1x\n"
    "fJkbqmDcgNhlNc/u9cG3DOvFWczRAeRGlVKThI5CPgCtNkD7DEiVA5q6vwKBgQDF\n"
    "vVswa8VI24Wpm7Ip67/yky80W92OKIywn53YNK1JtJ+YBMhHBuiIdzGmBrXDZNJ6\n"
    "79/rwf2O/zlRcrVsc+hT9KXlzVkG4+NlMIAg42uSqcYK5D6HfV0nrugtdh8QRHea\n"
    "X5ttjmJT5p0jKF35r/mhZcC9yyyuT+gN+A09WgjTwQKBgFHHcMhiyC/ApPR1IQvn\n"
    "x/JBZaOlhx4EspmvTaVzoTnSn3P8F2UhgMtWNdj6SQ621r9uGuzrIL1By3J3LUYM\n"
    "TPP1vr9jz6p4UZIi65iv+GnZeLhZGFTr2NGIz7O5LQElRRTabDUDb43I9H/SA/hb\n"
    "HNOXcASSWqalqvyy5/0ecjzd\n"
    "-----END PRIVATE KEY-----\n";
