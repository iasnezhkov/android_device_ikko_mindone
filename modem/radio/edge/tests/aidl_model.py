# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 The LineageOS Project

from pathlib import Path
import re
from generate import has_aidl, type_path

SPDX = '/*\n * SPDX-License-Identifier: Apache-2.0\n * SPDX-FileCopyrightText: 2026 The LineageOS Project\n */\n\n'
PRIMITIVES = {'boolean':'bool','byte':'int8_t','int':'int32_t','long':'int64_t','float':'float','double':'double','String':'std::string'}
FIXTURES = Path(__file__).resolve().parent / 'fixtures'

HOST_AIDL_DEFS = {
    'android.hardware.radio.AccessNetwork': ('enum', [('UNKNOWN',0),('GERAN',1),('UTRAN',2),('EUTRAN',3),('CDMA2000',4),('IWLAN',5),('NGRAN',6)]),
    'android.hardware.radio.RadioError': ('enum', [('NONE',0),('RADIO_NOT_AVAILABLE',1),('GENERIC_FAILURE',2),('REQUEST_NOT_SUPPORTED',6),('SIM_ABSENT',11),('INTERNAL_ERR',38),('MODEM_ERR',40),('SIM_ERR',43),('INVALID_ARGUMENTS',44),('SIM_BUSY',51),('OPERATION_NOT_ALLOWED',54),('EMPTY_RECORD',55),('INVALID_RESPONSE',66),('OEM_ERROR_1',501)]),
    'android.hardware.radio.RadioIndicationType': ('enum', [('UNSOLICITED',0),('UNSOLICITED_ACK_EXP',1)]),
    'android.hardware.radio.RadioResponseType': ('enum', [('SOLICITED',0),('SOLICITED_ACK',1),('SOLICITED_ACK_EXP',2)]),
    'android.hardware.radio.RadioResponseInfo': ('parcelable', [('android.hardware.radio.RadioResponseType','type',False),('int','serial',False),('android.hardware.radio.RadioError','error',False)], []),
    'android.hardware.radio.RadioTechnology': ('enum', [('UNKNOWN',0),('GPRS',1),('UMTS',3),('LTE',14),('GSM',16)]),
    'android.hardware.radio.RadioTechnologyFamily': ('enum', [('THREE_GPP',0),('THREE_GPP2',1)]),
    'android.hardware.radio.network.CellConnectionStatus': ('enum', [('NONE',0),('PRIMARY_SERVING',1),('SECONDARY_SERVING',2)]),
    'android.hardware.radio.network.RegState': ('enum', [('NOT_REG_MT_NOT_SEARCHING_OP',0),('REG_HOME',1),('NOT_REG_MT_SEARCHING_OP',2),('REG_DENIED',3),('UNKNOWN',4),('REG_ROAMING',5)]),
    'android.hardware.radio.network.RegistrationFailCause': ('enum', [('NONE',0)]),
    'android.hardware.radio.network.OperatorInfo': ('parcelable', [('String','alphaLong',False),('String','alphaShort',False),('String','operatorNumeric',False),('int','status',False)], []),
    'android.hardware.radio.network.ClosedSubscriberGroupInfo': ('parcelable', [('boolean','csgIndication',False),('String','homeNodebName',False),('int','csgIdentity',False)], []),
    'android.hardware.radio.network.CellIdentityGsm': ('parcelable', [('String','mcc',False),('String','mnc',False),('int','lac',False),('int','cid',False),('int','arfcn',False),('byte','bsic',False),('android.hardware.radio.network.OperatorInfo','operatorNames',False),('String[]','additionalPlmns',False)], []),
    'android.hardware.radio.network.CellIdentityWcdma': ('parcelable', [('String','mcc',False),('String','mnc',False),('int','lac',False),('int','cid',False),('int','psc',False),('int','uarfcn',False),('android.hardware.radio.network.OperatorInfo','operatorNames',False),('String[]','additionalPlmns',False),('android.hardware.radio.network.ClosedSubscriberGroupInfo','csgInfo',True)], []),
    'android.hardware.radio.network.CellIdentityLte': ('parcelable', [('String','mcc',False),('String','mnc',False),('int','ci',False),('int','pci',False),('int','tac',False),('int','earfcn',False),('android.hardware.radio.network.OperatorInfo','operatorNames',False),('int','bandwidth',False),('String[]','additionalPlmns',False),('android.hardware.radio.network.ClosedSubscriberGroupInfo','csgInfo',True),('int[]','bands',False)], []),
    'android.hardware.radio.network.CellIdentity': ('union', [('boolean','noinit',False),('android.hardware.radio.network.CellIdentityGsm','gsm',False),('android.hardware.radio.network.CellIdentityWcdma','wcdma',False),('android.hardware.radio.network.CellIdentityLte','lte',False)], []),
    'android.hardware.radio.network.AccessTechnologySpecificInfo': ('union', [('boolean','noinit',False)], []),
    'android.hardware.radio.network.RegStateResult': ('parcelable', [('android.hardware.radio.network.RegState','regState',False),('android.hardware.radio.RadioTechnology','rat',False),('android.hardware.radio.network.RegistrationFailCause','reasonForDenial',False),('android.hardware.radio.network.CellIdentity','cellIdentity',False),('String','registeredPlmn',False),('android.hardware.radio.network.AccessTechnologySpecificInfo','accessTechnologySpecificInfo',False)], []),
    'android.hardware.radio.network.GsmSignalStrength': ('parcelable', [('int','signalStrength',False),('int','bitErrorRate',False),('int','timingAdvance',False)], []),
    'android.hardware.radio.network.CdmaSignalStrength': ('parcelable', [('int','dbm',False),('int','ecio',False)], []),
    'android.hardware.radio.network.EvdoSignalStrength': ('parcelable', [('int','dbm',False),('int','ecio',False),('int','signalNoiseRatio',False)], []),
    'android.hardware.radio.network.LteSignalStrength': ('parcelable', [('int','signalStrength',False),('int','rsrp',False),('int','rsrq',False),('int','rssnr',False),('int','cqi',False),('int','timingAdvance',False),('int','cqiTableIndex',False)], []),
    'android.hardware.radio.network.TdscdmaSignalStrength': ('parcelable', [('int','signalStrength',False),('int','bitErrorRate',False),('int','rscp',False)], []),
    'android.hardware.radio.network.WcdmaSignalStrength': ('parcelable', [('int','signalStrength',False),('int','bitErrorRate',False),('int','rscp',False),('int','ecno',False)], []),
    'android.hardware.radio.network.NrSignalStrength': ('parcelable', [('int','ssRsrp',False),('int','ssRsrq',False),('int','ssSinr',False),('int','csiRsrp',False),('int','csiRsrq',False),('int','csiSinr',False),('int','csiCqiTableIndex',False),('int[]','csiCqiReport',False),('int','timingAdvance',False)], []),
    'android.hardware.radio.network.SignalStrength': ('parcelable', [('android.hardware.radio.network.GsmSignalStrength','gsm',False),('android.hardware.radio.network.CdmaSignalStrength','cdma',False),('android.hardware.radio.network.EvdoSignalStrength','evdo',False),('android.hardware.radio.network.LteSignalStrength','lte',False),('android.hardware.radio.network.TdscdmaSignalStrength','tdscdma',False),('android.hardware.radio.network.WcdmaSignalStrength','wcdma',False),('android.hardware.radio.network.NrSignalStrength','nr',False)], []),
    'android.hardware.radio.network.CellInfoGsm': ('parcelable', [('android.hardware.radio.network.CellIdentityGsm','cellIdentityGsm',False),('android.hardware.radio.network.GsmSignalStrength','signalStrengthGsm',False)], []),
    'android.hardware.radio.network.CellInfoWcdma': ('parcelable', [('android.hardware.radio.network.CellIdentityWcdma','cellIdentityWcdma',False),('android.hardware.radio.network.WcdmaSignalStrength','signalStrengthWcdma',False)], []),
    'android.hardware.radio.network.CellInfoLte': ('parcelable', [('android.hardware.radio.network.CellIdentityLte','cellIdentityLte',False),('android.hardware.radio.network.LteSignalStrength','signalStrengthLte',False)], []),
    'android.hardware.radio.network.CellInfoRatSpecificInfo': ('union', [('android.hardware.radio.network.CellInfoGsm','gsm',False),('android.hardware.radio.network.CellInfoWcdma','wcdma',False),('android.hardware.radio.network.CellInfoLte','lte',False)], []),
    'android.hardware.radio.network.CellInfo': ('parcelable', [('boolean','registered',False),('android.hardware.radio.network.CellConnectionStatus','connectionStatus',False),('android.hardware.radio.network.CellInfoRatSpecificInfo','ratSpecificInfo',False)], []),
    'android.hardware.radio.network.SignalThresholdInfo': ('parcelable', [('int','signalMeasurement',False),('int','hysteresisMs',False),('int','hysteresisDb',False),('int[]','thresholds',False),('boolean','isEnabled',False),('android.hardware.radio.AccessNetwork','ran',False)], []),
    'android.hardware.radio.network.BarringInfo': ('parcelable', [('int','serviceType',False)], []),
    'android.hardware.radio.modem.RadioState': ('enum', [('OFF',0),('UNAVAILABLE',1),('ON',10)]),
    'android.hardware.radio.modem.DeviceStateType': ('enum', [('POWER_SAVE_MODE',0),('CHARGING_STATE',1),('LOW_DATA_EXPECTED',2)]),
    'android.hardware.radio.modem.ImeiInfo': ('parcelable', [('android.hardware.radio.modem.ImeiInfo.ImeiType','type',False),('String','imei',False),('String','svn',False)], ['ImeiType']),
    'android.hardware.radio.modem.ActivityStatsTechSpecificInfo': ('parcelable', [('android.hardware.radio.AccessNetwork','rat',False),('int','frequencyRange',False),('int[]','txmModetimeMs',False),('int','rxModeTimeMs',False)], []),
    'android.hardware.radio.modem.ActivityStatsInfo': ('parcelable', [('int','sleepModeTimeMs',False),('int','idleModeTimeMs',False),('android.hardware.radio.modem.ActivityStatsTechSpecificInfo[]','techSpecificInfo',False)], []),
    'android.hardware.radio.modem.RadioCapability': ('parcelable', [('int','session',False),('int','phase',False),('int','raf',False),('String','logicalModemUuid',False),('int','status',False)], []),
    'android.hardware.radio.modem.HardwareConfig': ('parcelable', [('int','type',False)], []),
    'android.hardware.radio.modem.NvItem': ('enum', [('CDMA_MEID',1)]),
    'android.hardware.radio.modem.NvWriteItem': ('parcelable', [('android.hardware.radio.modem.NvItem','itemId',False),('String','value',False)], []),
    'android.hardware.radio.modem.ResetNvType': ('enum', [('RELOAD',0)]),
    'android.hardware.radio.config.MultipleEnabledProfilesMode': ('enum', [('NONE',0)]),
    'android.hardware.radio.config.SlotPortMapping': ('parcelable', [('int','physicalSlotId',False),('int','portId',False)], []),
    'android.hardware.radio.config.SimPortInfo': ('parcelable', [('String','iccId',False),('int','logicalSlotId',False),('boolean','portActive',False)], []),
    'android.hardware.radio.config.SimSlotStatus': ('parcelable', [('int','cardState',False),('String','atr',False),('String','eid',False),('android.hardware.radio.config.SimPortInfo[]','portInfo',False),('android.hardware.radio.config.MultipleEnabledProfilesMode','supportedMepMode',False)], []),
    'android.hardware.radio.config.PhoneCapability': ('parcelable', [('byte','maxActiveData',False),('byte','maxActiveInternetData',False),('boolean','isInternetLingeringSupported',False),('byte[]','logicalModemIds',False),('byte','maxActiveVoice',False)], []),
    'android.hardware.radio.sim.PinState': ('enum', [('UNKNOWN',0)]),
    'android.hardware.radio.sim.PersoSubstate': ('enum', [('UNKNOWN',0)]),
    'android.hardware.radio.sim.AppStatus': ('parcelable', [('int','appType',False),('int','appState',False),('android.hardware.radio.sim.PersoSubstate','persoSubstate',False),('String','aidPtr',False),('String','appLabelPtr',False),('boolean','pin1Replaced',False),('android.hardware.radio.sim.PinState','pin1',False),('android.hardware.radio.sim.PinState','pin2',False)], []),
    'android.hardware.radio.sim.ImsiEncryptionInfo': ('parcelable', [('String','mcc',False),('String','mnc',False),('byte[]','carrierKey',False),('String','keyIdentifier',False),('long','expirationTime',False),('byte','keyType',False)], []),
    'android.hardware.radio.sim.CardStatus': ('parcelable', [('int','cardState',False),('android.hardware.radio.sim.PinState','universalPinState',False),('int','gsmUmtsSubscriptionAppIndex',False),('int','cdmaSubscriptionAppIndex',False),('int','imsSubscriptionAppIndex',False),('android.hardware.radio.sim.AppStatus[]','applications',False),('String','atr',False),('String','iccid',False),('String','eid',False),('android.hardware.radio.config.SlotPortMapping','slotMap',False),('android.hardware.radio.config.MultipleEnabledProfilesMode','supportedMepMode',False)], []),
    'android.hardware.radio.voice.AudioQuality': ('enum', [('UNSPECIFIED',0)]),
    'android.hardware.radio.voice.TtyMode': ('enum', [('OFF',0),('FULL',1),('HCO',2),('VCO',3)]),
    'android.hardware.radio.voice.UusInfo': ('parcelable', [('int','uusType',False),('int','uusDcs',False),('String','uusData',False)], []),
    'android.hardware.radio.voice.Call': ('parcelable', [('int','state',False),('int','index',False),('int','toa',False),('boolean','isMpty',False),('boolean','isMT',False),('byte','als',False),('boolean','isVoice',False),('boolean','isVoicePrivacy',False),('String','number',False),('int','numberPresentation',False),('String','name',False),('int','namePresentation',False),('android.hardware.radio.voice.UusInfo[]','uusInfo',False),('android.hardware.radio.voice.AudioQuality','audioQuality',False),('String','forwardedNumber',False)], []),
    'android.hardware.radio.voice.Dial': ('parcelable', [('String','address',False),('int','clir',False),('android.hardware.radio.voice.UusInfo[]','uusInfo',False)], []),
    'android.hardware.radio.messaging.GsmBroadcastSmsConfigInfo': ('parcelable', [('int','fromServiceId',False),('int','toServiceId',False),('int','fromCodeScheme',False),('int','toCodeScheme',False),('boolean','selected',False)], []),
    'android.hardware.radio.messaging.GsmSmsMessage': ('parcelable', [('String','smscPdu',False),('String','pdu',False)], []),
    'android.hardware.radio.messaging.SendSmsResult': ('parcelable', [('int','messageRef',False),('String','ackPDU',False),('int','errorCode',False)], []),
    'android.hardware.radio.messaging.SmsAcknowledgeFailCause': ('enum', [('MEMORY_CAPACITY_EXCEEDED',211),('UNSPECIFIED_ERROR',255)]),
    'android.hardware.radio.data.PdpProtocolType': ('enum', [('UNKNOWN',-1),('IP',0),('IPV6',1),('IPV4V6',2),('PPP',3),('NON_IP',4),('UNSTRUCTURED',5)]),
    'android.hardware.radio.data.ApnAuthType': ('enum', [('NO_PAP_NO_CHAP',0),('PAP_NO_CHAP',1),('NO_PAP_CHAP',2),('PAP_CHAP',3)]),
    'android.hardware.radio.data.DataRequestReason': ('enum', [('NORMAL',1),('SHUTDOWN',2),('HANDOVER',3)]),
    'android.hardware.radio.data.DataProfileInfo': ('parcelable', [('int','profileId',False),('String','apn',False),('android.hardware.radio.data.PdpProtocolType','protocol',False),('android.hardware.radio.data.PdpProtocolType','roamingProtocol',False),('android.hardware.radio.data.ApnAuthType','authType',False),('String','user',False),('String','password',False),('int','type',False),('int','maxConnsTime',False),('int','maxConns',False),('int','waitTime',False),('boolean','enabled',False),('int','supportedApnTypesBitmap',False),('int','bearerBitmap',False),('int','mtuV4',False),('int','mtuV6',False),('boolean','preferred',False),('boolean','persistent',False),('boolean','alwaysOn',False)], []),
    'android.hardware.radio.ims.SrvccCall': ('parcelable', [('int','index',False)], []),
    'android.hardware.radio.ims.ImsRegistration': ('parcelable', [('int','regState',False)], []),
    'android.hardware.radio.ims.ImsTrafficType': ('enum', [('EMERGENCY',0)]),
    'android.hardware.radio.ims.ImsStreamType': ('enum', [('AUDIO',1),('VIDEO',2)]),
    'android.hardware.radio.ims.ImsStreamDirection': ('enum', [('UPLINK',1),('DOWNLINK',2)]),
    'android.hardware.radio.ims.EpsFallbackReason': ('enum', [('NO_NETWORK_TRIGGER',1)]),
    'android.hardware.radio.ims.ConnectionFailureInfo': ('parcelable', [('int','failureReason',False)], []),
    'android.hardware.radio.ims.ImsCall': ('parcelable', [('int','index',False)], ['Direction']),
    'android.hardware.radio.sap.SapApduType': ('enum', [('APDU',0),('APDU7816',1)]),
    'android.hardware.radio.sap.SapConnectRsp': ('enum', [('SUCCESS',0),('CONNECT_FAILURE',1),('MSG_SIZE_TOO_LARGE',2),('MSG_SIZE_TOO_SMALL',3),('CONNECT_OK_CALL_ONGOING',4)]),
    'android.hardware.radio.sap.SapResultCode': ('enum', [('SUCCESS',0),('GENERIC_FAILURE',1),('CARD_NOT_ACCESSSIBLE',2),('CARD_ALREADY_POWERED_OFF',3),('CARD_REMOVED',4),('CARD_ALREADY_POWERED_ON',5),('DATA_NOT_AVAILABLE',6),('NOT_SUPPORTED',7)]),
    'android.hardware.radio.sap.SapTransferProtocol': ('enum', [('T0',0),('T1',1)]),
}


class Model:
    def __init__(self, aidl, output):
        self.aidl = aidl
        self.output = output
        self.done = set()
        self.use_aidl = has_aidl(aidl)

    def cpp(self, name, nullable=False):
        if name.endswith('[]'):
            result = 'std::vector<' + ('uint8_t' if name[:-2]=='byte' else self.cpp(name[:-2])) + '>'
        else:
            result = PRIMITIVES.get(name, '::aidl::' + name.replace('.', '::'))
        return 'std::optional<' + result + '>' if nullable else result

    def emit_stub(self, name):
        parts = name.split('.')
        if name not in HOST_AIDL_DEFS:
            parent = name.rsplit('.', 1)[0]
            if parent in HOST_AIDL_DEFS:
                self.add(parent)
                return
            raise ValueError(f'Missing host AIDL stub: {name}')
        spec = HOST_AIDL_DEFS[name]
        category = spec[0]
        simple = parts[-1]
        if category == 'enum':
            header = [SPDX, '#pragma once\n#include <cstdint>\n', 'namespace aidl::' + '::'.join(parts[:-1]) + ' {\n']
            entries = ', '.join(f'{k} = {v}' for k, v in spec[1])
            header.append(f'enum class {simple} : int32_t {{ {entries} }};\n}}\n')
        else:
            fields, nested = spec[1], spec[2]
            for enum_name in nested:
                self.done.add(name + '.' + enum_name)
            includes = []
            for t, _, _ in fields:
                base = t.removesuffix('[]')
                if base not in PRIMITIVES and not base.startswith(name + '.'):
                    if base not in self.done:
                        self.add(base)
                    includes.append('#include <aidl/' + base.replace('.', '/') + '.h>\n')
            header = [SPDX, '#pragma once\n#include <cstdint>\n#include <string>\n#include <vector>\n#include <optional>\n#include <variant>\n#include <utility>\n', *includes, 'namespace aidl::' + '::'.join(parts[:-1]) + ' {\n']
            header.append(f'struct {simple} {{\n')
            for enum_name in nested:
                header.append(f'    enum class {enum_name} : int32_t {{ ModelValue = 0 }};\n')
            if name.endswith('.OperatorInfo'):
                header.append('    static constexpr int32_t STATUS_UNKNOWN = 0;\n')
            if category == 'union':
                header.append('    enum class Tag { ' + ','.join(f for _, f, _ in fields) + ' };\n')
                header.append('    std::variant<' + ','.join(self.cpp(t, nullable) for t, _, nullable in fields) + '> value;\n')
                header.append('    template<Tag T, typename V> void set(V&& input) { value.template emplace<static_cast<size_t>(T)>(std::forward<V>(input)); }\n')
                header.append('    template<Tag T> const auto& get() const { return std::get<static_cast<size_t>(T)>(value); }\n')
                header.append('    Tag getTag() const { return static_cast<Tag>(value.index()); }\n')
            else:
                for t, f, nullable in fields:
                    header.append('    ' + self.cpp(t, nullable) + ' ' + f + '{};\n')
            header.append('};\n}\n')
        path = self.output / 'aidl' / Path(*parts).with_suffix('.h')
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(''.join(header))

    def add(self, name):
        if name in self.done or name in PRIMITIVES:
            return
        self.done.add(name)
        if not self.use_aidl:
            self.emit_stub(name)
            return
        parts = name.split('.')
        source = type_path(self.aidl, name)
        if source.stem != parts[-1]:
            self.add(name.rsplit('.', 1)[0])
            return
        text = re.sub(r'/\*.*?\*/|//[^\n]*','',source.read_text(),flags=re.S)
        text = text.replace('@nullable', 'Nullable')
        text = re.sub(r'@\w+(?:\([^)]*\))?','',text)
        match = re.search(r'\b(parcelable|union|enum)\s+(\w+)\s*\{(.*)\}',text,re.S)
        if not match:
            raise ValueError(name)
        category, simple, body = match.groups()
        nested=[]
        for enum in re.finditer(r'enum\s+(\w+)\s*\{[^}]*\}',body):
            nested.append(enum[1])
            self.done.add(name+'.'+enum[1])
        body = re.sub(r'enum\s+\w+\s*\{[^}]*\}','',body)
        fields=[]
        if category!='enum':
            for entry in body.split(';'):
                entry=entry.strip()
                if not entry or entry.startswith('const '):continue
                entry=entry.split('=')[0].strip()
                field=re.fullmatch(r'(Nullable\s+)?([\w.]+(?:\[\])?)\s+(\w+)',entry)
                if not field:raise ValueError((name,entry))
                fields.append((field[2],field[3],bool(field[1])))
        includes=[]
        for t,_,_ in fields:
            base=t.removesuffix('[]')
            if base not in PRIMITIVES and base not in self.done:
                self.add(base)
            if base not in PRIMITIVES and not base.startswith(name+'.'):
                includes.append('#include <aidl/'+base.replace('.','/')+'.h>\n')
        header=[SPDX,'#pragma once\n#include <cstdint>\n#include <string>\n#include <vector>\n#include <optional>\n#include <variant>\n#include <utility>\n',*includes,'namespace aidl::'+'::'.join(parts[:-1])+' {\n']
        if category=='enum':
            names = [entry.strip() for entry in body.split(',') if entry.strip()]
            header.append(f'enum class {simple} : int32_t {{ '+','.join(names)+' };\n')
        else:
            header.append(f'struct {simple} {{\n')
            for enum in nested:header.append(f'    enum class {enum} : int32_t {{ ModelValue = 0 }};\n')
            if name.endswith('.OperatorInfo'):header.append('    static constexpr int32_t STATUS_UNKNOWN = 0;\n')
            if category=='union':
                header.append('    enum class Tag { '+','.join(f for _,f,_ in fields)+' };\n')
                header.append('    std::variant<'+','.join(self.cpp(t,nullable) for t,_,nullable in fields)+'> value;\n')
                header.append('    template<Tag T, typename V> void set(V&& input) { value.template emplace<static_cast<size_t>(T)>(std::forward<V>(input)); }\n')
                header.append('    template<Tag T> const auto& get() const { return std::get<static_cast<size_t>(T)>(value); }\n')
                header.append('    Tag getTag() const { return static_cast<Tag>(value.index()); }\n')
            else:
                for t,f,nullable in fields:header.append('    '+self.cpp(t,nullable)+' '+f+'{};\n')
            header.append('};\n')
        header.append('}\n')
        path=self.output/'aidl'/Path(*parts).with_suffix('.h')
        path.parent.mkdir(parents=True,exist_ok=True)
        path.write_text(''.join(header))


def _param_type(generator, model, arg):
    if 'cpp_parameter' in arg:
        return arg['cpp_parameter']
    if model.use_aidl:
        return generator.Types(model.aidl).parameter(arg)
    cpp = generator.InventoryTypes().cpp(arg)
    t = arg['type']
    scalar = t in PRIMITIVES or ('.' in t and not t.endswith('[]') and HOST_AIDL_DEFS.get(t, ('',))[0] == 'enum')
    return cpp if scalar and not arg.get('nullable') else f'const {cpp}&'


def _cpp_type(generator, model, arg):
    if 'cpp_type' in arg:
        return arg['cpp_type']
    return generator.Types(model.aidl).cpp(arg) if model.use_aidl else generator.InventoryTypes().cpp(arg)


def _header_for(generator, model, base):
    if model.use_aidl:
        return 'aidl/' + Path(*generator.type_path(model.aidl, base).relative_to(model.aidl).parts[3:]).with_suffix('').as_posix() + '.h'
    return generator.InventoryTypes().header_for(base)


def route_environment(model, generator, inventory, root):
    from route_schema import ROUTES
    output = model.output
    model.add('android.hardware.radio.RadioResponseInfo')
    model.add('android.hardware.radio.RadioError')
    (output/'Edge.h').write_text((FIXTURES / 'route-edge.h').read_text())
    logging=output/'android-base/logging.h'
    logging.parent.mkdir(exist_ok=True)
    logging.write_text((FIXTURES / 'mock-logging.h').read_text())
    fixtures=[SPDX,'#include "Edge.h"\n#include <cassert>\n#include <iostream>\n']
    for domain in generator.DOMAINS:
        selected=[route for route in ROUTES if route['service']==domain]
        title=domain.title()
        header=[SPDX,'#pragma once\n#include "Edge.h"\n#include <optional>\n#include <string>\n#include <tuple>\n#include <vector>\n']
        aliases=[]
        callbacks=[]
        for route in selected:
            method=next(item for item in inventory['services'][domain]['methods'] if item['name']==route['method'])
            for arg in method['parameters']+method['response']['parameters']:
                if arg['name']=='serial':continue
                base=arg['type'].removesuffix('[]')
                if '.' in base:
                    model.add(base)
                    header.append('#include <'+_header_for(generator, model, base)+'>\n')
            name=route['method']; camel=name[0].upper()+name[1:]
            parameters=[arg for arg in method['parameters'] if arg['name']!='serial']
            aliases.append('using '+camel+'Arguments = std::tuple<'+','.join(_cpp_type(generator, model, arg) for arg in parameters)+'>;\n')
            response=method['response']
            signature=', '.join(_param_type(generator, model, arg)+(' info' if i==0 else '') for i,arg in enumerate(response['parameters']))
            callbacks.append('virtual ::ndk::ScopedAStatus '+response['name']+'('+signature+') { last=info; return ::ndk::ScopedAStatus::ok(); }\n')
        header.append('namespace aidl::android::hardware::radio::'+domain+' {\nstruct IRadio'+title+'Response : ::ndk::ICInterface { RadioResponseInfo last;\n'+''.join(callbacks)+'};\n}\n')
        header.append('namespace mindone::radio { struct Radio'+title+' {\n'+''.join(aliases)+'}; }\n')
        path=output/'generated'/('Radio'+title+'.h');path.parent.mkdir(exist_ok=True);path.write_text(''.join(header))
        fixtures.append('#include "generated/Radio'+title+'.h"\n')
    fixtures.append('using namespace mindone::radio;\nstatic mr_request submitted;\nstatic int submissions=0;\nextern "C" int32_t mr_submit(mr_runtime runtime,uint64_t id,const mr_request* request) { assert(runtime==7 && id==9); submitted=*request; ++submissions; return MR_OK; }\nint main() { auto routes=makeRoutes(); ResponseInfo info{}; info.error=RadioError::REQUEST_NOT_SUPPORTED; mr_value invalid{};\n')
    for route in ROUTES:
        domain=route['service'];title=domain.title();name=route['method'];camel=name[0].upper()+name[1:]
        fixtures.append('{ Radio'+title+'::'+camel+'Arguments args{};\n')
        if name=='setNumOfLiveModems':fixtures.append('std::get<0>(args)=1;\n')
        if name=='setLinkCapacityReportingCriteria':fixtures.append('std::get<5>(args)=static_cast<::aidl::android::hardware::radio::AccessNetwork>(1);\n')
        if name=='setCarrierInfoForImsiEncryption':fixtures.append('std::get<0>(args).mcc="440"; std::get<0>(args).mnc="10"; std::get<0>(args).carrierKey={1}; std::get<0>(args).keyType=1;\n')
        if name=='iccOpenLogicalChannel':fixtures.append('std::get<0>(args)="A0000000871002";\n')
        if name=='iccCloseLogicalChannel':fixtures.append('std::get<0>(args)=1;\n')
        if name=='dial':fixtures.append('std::get<0>(args).address="+819012345678";\n')
        if name=='hangup':fixtures.append('std::get<0>(args)=1;\n')
        if name=='deactivateDataCall':fixtures.append('std::get<0>(args)=1;\n')
        if name=='sendSms':fixtures.append('std::get<0>(args).pdu="01000491214300000141";\n')
        fixtures.append(f'auto& route=routes.at({{Service::{title},Method::{title+camel}}});\nconst auto before=submissions; assert(route.submit(7,9,std::any(args))==MR_OK); assert(submissions==before+1 && submitted.kind=={route["kind"]});\n')
        expected = __import__('route_schema').SHAPES.get(route['shape'])
        if expected:
            fixtures.append(f'mr_value valid{{}}; valid.kind={expected[0]}; valid.card.gsm_umts_subscription_app_index=-1; valid.card.cdma_subscription_app_index=-1; valid.card.ims_subscription_app_index=-1;\n')
        fixtures.append('auto callback=std::make_shared<::aidl::android::hardware::radio::'+domain+'::IRadio'+title+'Response>(); Snapshot snapshot{callback}; info.error=RadioError::REQUEST_NOT_SUPPORTED; route.reply(snapshot,info,nullptr); assert(callback->last.error==RadioError::REQUEST_NOT_SUPPORTED); info.error=RadioError::NONE; route.reply(snapshot,info,&invalid); assert(callback->last.error==RadioError::INVALID_RESPONSE); \n')
        if expected:fixtures.append('route.reply(snapshot,info,&valid); assert(callback->last.error==RadioError::NONE);\n')
        fixtures.append('}\n')
    fixtures.append('for (const auto& [key, route] : routes) { static_cast<void>(route); assert(key.first != Service::Ims); }\n')
    fixtures.append('auto& invalidRoute=routes.at({Service::Network,Method::NetworkSetLinkCapacityReportingCriteria}); const auto before=submissions; assert(invalidRoute.submit(7,9,std::any(RadioNetwork::SetLinkCapacityReportingCriteriaArguments{}))==MR_INVALID_ARGUMENT && submissions==before);\n')
    fixtures.append('auto rejected=[&](Service service,Method method,std::any args) { const auto before=submissions; assert(routes.at({service,method}).submit(7,9,args)==MR_INVALID_ARGUMENT && submissions==before); };\n')
    fixtures.append('RadioModem::SendDeviceStateArguments device{}; std::get<0>(device)=static_cast<::aidl::android::hardware::radio::modem::DeviceStateType>(3); rejected(Service::Modem,Method::ModemSendDeviceState,device);\n')
    fixtures.append('RadioVoice::SetTtyModeArguments tty{static_cast<::aidl::android::hardware::radio::voice::TtyMode>(4)}; rejected(Service::Voice,Method::VoiceSetTtyMode,tty);\n')
    fixtures.append('rejected(Service::Config,Method::ConfigSetNumOfLiveModems,RadioConfig::SetNumOfLiveModemsArguments{});\n')
    fixtures.append('RadioSim::SetCarrierInfoForImsiEncryptionArguments key{}; rejected(Service::Sim,Method::SimSetCarrierInfoForImsiEncryption,key);\n')
    fixtures.append('rejected(Service::Sim,Method::SimIccOpenLogicalChannel,RadioSim::IccOpenLogicalChannelArguments{"ZZ",0});\n')
    fixtures.append('rejected(Service::Sim,Method::SimIccCloseLogicalChannel,RadioSim::IccCloseLogicalChannelArguments{0});\n')
    fixtures.append('rejected(Service::Voice,Method::VoiceDial,RadioVoice::DialArguments{});\n')
    fixtures.append('rejected(Service::Voice,Method::VoiceHangup,RadioVoice::HangupArguments{33});\n')
    fixtures.append('rejected(Service::Data,Method::DataDeactivateDataCall,RadioData::DeactivateDataCallArguments{0,::aidl::android::hardware::radio::data::DataRequestReason::NORMAL});\n')
    fixtures.append('rejected(Service::Messaging,Method::MessagingSendSms,RadioMessaging::SendSmsArguments{});\n')
    fixtures.append('RadioModem::SetRadioPowerArguments power{false,true,true}; assert(routes.at({Service::Modem,Method::ModemSetRadioPower}).submit(7,9,std::any(power))==MR_OK && !submitted.for_emergency_call && !submitted.preferred_for_emergency_call);\n')
    fixtures.append('auto alternate=makeRoutes(MR_REQUEST_MODEM_GET_UICC_APPLICATIONS_ENABLEMENT); assert(alternate.at({Service::Sim,Method::SimAreUiccApplicationsEnabled}).submit(7,9,std::any(RadioSim::AreUiccApplicationsEnabledArguments{}))==MR_OK && submitted.kind==MR_REQUEST_MODEM_GET_UICC_APPLICATIONS_ENABLEMENT);\n')
    fixtures.append('std::cout << "48 route encoders and error/tag checks passed\\n"; }\n')
    (output/'route-tests.cpp').write_text(''.join(fixtures))
    (output/'Routes.cpp').write_text((root/'Routes.cpp').read_text())


def ims_environment(model, generator, inventory, root):
    output = model.output
    methods = inventory['services']['ims']['methods']
    model.add('android.hardware.radio.RadioResponseInfo')
    model.add('android.hardware.radio.RadioError')
    includes = {'#include "Edge.h"\n'}
    for method in methods:
        for arg in method['parameters'] + method.get('response', {}).get('parameters', []):
            base = arg['type'].removesuffix('[]')
            if '.' in base and not base.rsplit('.', 1)[-1].startswith('IRadio'):
                model.add(base)
                includes.add('#include <' + _header_for(generator, model, base) + '>\n')
    prefix = SPDX + '#pragma once\n' + ''.join(sorted(includes))
    namespace = 'namespace aidl::android::hardware::radio::ims {\n'
    response = [prefix, namespace, 'struct IRadioImsResponse : ::ndk::ICInterface { int calls = 0; int serial = 0; std::string method;\n']
    base = [prefix, '#include "IRadioImsResponse.h"\n#include "IRadioImsIndication.h"\n', namespace, 'struct BnRadioIms : ::ndk::ICInterface {\n']
    fixture = [SPDX, '#include "RadioIms.h"\n#include <cassert>\nusing namespace mindone::radio;\nint main() { auto edge = std::make_shared<Edge>(); RadioIms radio(edge); auto response = std::make_shared<::aidl::android::hardware::radio::ims::IRadioImsResponse>(); auto indication = std::make_shared<::aidl::android::hardware::radio::ims::IRadioImsIndication>(); radio.setResponseFunctions(response, indication); assert(edge->snapshot.response == response && edge->indication == indication);\n']
    for method in methods:
        signature = ', '.join(_param_type(generator, model, arg) for arg in method['parameters'])
        base.append('virtual ::ndk::ScopedAStatus ' + method['name'] + '(' + signature + ') = 0;\n')
        if not method['serial']:
            continue
        reply = method['response']
        signature = ', '.join(_param_type(generator, model, arg) + ' p_' + arg['name'] for arg in reply['parameters'])
        body = 'assert(p_info.error == ::aidl::android::hardware::radio::RadioError::REQUEST_NOT_SUPPORTED); ++calls; serial = p_info.serial; method = "' + reply['name'] + '"; '
        if method['name'] == 'startImsTraffic':
            body += 'assert(!p_failureInfo.has_value()); '
        response.append('::ndk::ScopedAStatus ' + reply['name'] + '(' + signature + ') { ' + body + 'return ::ndk::ScopedAStatus::ok(); }\n')
        args = ', '.join('42' if arg['name'] == 'serial' else '{}' for arg in method['parameters'])
        fixture.append('{ const auto before = response->calls; radio.' + method['name'] + '(' + args + '); assert(response->calls == before + 1 && response->serial == 42 && response->method == "' + reply['name'] + '"); }\n')
    response.append('};\n}\n')
    base.append('};\n}\n')
    fixture.append('assert(edge->calls == 7 && response->calls == 7); }\n')
    directory = output / 'aidl/android/hardware/radio/ims'
    directory.mkdir(parents=True, exist_ok=True)
    (directory / 'IRadioImsResponse.h').write_text(''.join(response))
    (directory / 'IRadioImsIndication.h').write_text(prefix + namespace + 'struct IRadioImsIndication : ::ndk::ICInterface {};\n}\n')
    (directory / 'BnRadioIms.h').write_text(''.join(base))
    (output / 'Edge.h').write_text((FIXTURES / 'ims-edge.h').read_text())
    (output / 'route-edge.h').write_text((FIXTURES / 'route-edge.h').read_text())
    (output / 'generated').mkdir(exist_ok=True)
    for name in ('Methods.h', 'RadioIms.h', 'RadioIms.cpp'):
        (output / 'generated' / name).write_text((root / 'generated' / name).read_text())
    (output / 'ims-tests.cpp').write_text(''.join(fixture))


def indication_environment(model, root):
    output = model.output
    model.add('android.hardware.radio.RadioIndicationType')
    model.add('android.hardware.radio.modem.RadioState')
    (output/'Callbacks.h').write_text((FIXTURES / 'indication-callbacks.h').read_text())
    for domain in ('Modem','Network','Sim'):
        methods = {
            'Modem': '::ndk::ScopedAStatus rilConnected(T) { events.push_back("connected"); return {}; }\n::ndk::ScopedAStatus radioStateChanged(T, RadioState state) { events.push_back("state:"+std::to_string(static_cast<int32_t>(state))); return {}; }\n::ndk::ScopedAStatus modemReset(T, const std::string&) { events.push_back("reset"); return {}; }\n',
            'Network': '::ndk::ScopedAStatus networkStateChanged(T) { events.push_back("network"); return {}; }\n::ndk::ScopedAStatus currentSignalStrength(T, const SignalStrength& signal) { events.push_back("signal:"+std::to_string(signal.lte.rsrp)); return {}; }\n',
            'Sim': '::ndk::ScopedAStatus simStatusChanged(T) { events.push_back("sim"); return {}; }\n',
        }
        content = SPDX + '#pragma once\n#include "Callbacks.h"\n#include <aidl/android/hardware/radio/RadioIndicationType.h>\n#include <aidl/android/hardware/radio/modem/RadioState.h>\n#include <aidl/android/hardware/radio/network/SignalStrength.h>\nnamespace aidl::android::hardware::radio::'+domain.lower()+' {\nstruct IRadio'+domain+'Indication : ::ndk::ICInterface {\nusing T = ::aidl::android::hardware::radio::RadioIndicationType;\n'+methods[domain].replace('events.', '::mindone::radio::events.')+'};\n}\n'
        path = output/'aidl/android/hardware/radio'/domain.lower()/('IRadio'+domain+'Indication.h')
        path.parent.mkdir(parents=True,exist_ok=True)
        path.write_text(content)
    logging=output/'android-base/logging.h'
    logging.parent.mkdir(exist_ok=True)
    logging.write_text((FIXTURES / 'mock-logging.h').read_text())
    for name in ('Indications.cpp','Indications.h'):
        (output/name).write_text((root/name).read_text())


def _write_direct_edge(output):
    (output / 'route-edge.h').write_text((FIXTURES / 'route-edge.h').read_text())
    (output / 'Edge.h').write_text((FIXTURES / 'direct-edge.h').read_text())


def _write_mock_binder(output):
    android_dir = output / 'android'
    android_dir.mkdir(parents=True, exist_ok=True)
    for dst, src in [
        ('binder_status.h', 'mock-binder-status.h'),
        ('binder_ibinder.h', 'mock-binder-ibinder.h'),
        ('binder_stability.h', 'mock-binder-stability.h'),
        ('binder_parcel.h', 'mock-binder-parcel.h'),
        ('binder_interface_utils.h', 'mock-binder-interface-utils.h'),
    ]:
        (android_dir / dst).write_text((FIXTURES / src).read_text())


def sap_environment(model, root):
    output = model.output
    model.add('android.hardware.radio.RadioResponseInfo')
    model.add('android.hardware.radio.RadioError')
    for name in ('SapApduType', 'SapConnectRsp', 'SapResultCode', 'SapTransferProtocol'):
        model.add('android.hardware.radio.sap.' + name)
    _write_direct_edge(output)
    sap_dir = output / 'aidl/android/hardware/radio/sap'
    sap_dir.mkdir(parents=True, exist_ok=True)
    (sap_dir / 'ISapCallback.h').write_text((FIXTURES / 'sap-callback.h').read_text())
    (sap_dir / 'BnSap.h').write_text((FIXTURES / 'sap-bn.h').read_text())
    (output / 'RadioSap.h').write_text((root / 'RadioSap.h').read_text())
    (output / 'RadioSap.cpp').write_text((root / 'RadioSap.cpp').read_text())


def mtk_radio_ex_environment(model, root):
    output = model.output
    model.add('android.hardware.radio.RadioResponseInfo')
    model.add('android.hardware.radio.RadioError')
    _write_direct_edge(output)
    _write_mock_binder(output)
    (output / 'MtkRadioEx.h').write_text((root / 'MtkRadioEx.h').read_text())
    (output / 'MtkRadioEx.cpp').write_text((root / 'MtkRadioEx.cpp').read_text())


def edge_lifecycle_environment(model, root):
    output = model.output
    model.add('android.hardware.radio.RadioResponseInfo')
    model.add('android.hardware.radio.RadioResponseType')
    model.add('android.hardware.radio.RadioError')
    model.add('android.hardware.radio.RadioIndicationType')
    for name in re.findall(r'#include <aidl/(.*)\.h>', (root / 'Conversions.h').read_text()):
        model.add(name.replace('/', '.'))
    for name in ('RadioState', 'DeviceStateType', 'ImeiInfo', 'ActivityStatsInfo', 'RadioCapability',
                 'HardwareConfig', 'NvItem', 'NvWriteItem', 'ResetNvType'):
        model.add('android.hardware.radio.modem.' + name)
    _write_mock_binder(output)
    logging = output / 'android-base/logging.h'
    logging.parent.mkdir(exist_ok=True)
    logging.write_text((FIXTURES / 'mock-logging.h').read_text())
    mdir = output / 'aidl/android/hardware/radio/modem'
    mdir.mkdir(parents=True, exist_ok=True)
    (mdir / 'IRadioModemResponse.h').write_text((FIXTURES / 'modem-response.h').read_text())
    (mdir / 'IRadioModemIndication.h').write_text((FIXTURES / 'modem-indication.h').read_text())
    (mdir / 'BnRadioModem.h').write_text((FIXTURES / 'modem-bn.h').read_text())
    ndir = output / 'aidl/android/hardware/radio/network'
    ndir.mkdir(parents=True, exist_ok=True)
    (ndir / 'IRadioNetworkIndication.h').write_text((FIXTURES / 'network-indication.h').read_text())
    sdir = output / 'aidl/android/hardware/radio/sim'
    sdir.mkdir(parents=True, exist_ok=True)
    (sdir / 'IRadioSimIndication.h').write_text((FIXTURES / 'sim-indication.h').read_text())
