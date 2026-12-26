/*++

Module Name:

    displaytoptable.h

Abstract:

    The topology tables of the two monitor outputs, HDMI and DisplayPort
    (USB-C): hdmitoptable.h's with presence, and a name each on the bridge
    pin. Without one Windows names an output after the pin's category, so
    both would be "Digital Output". The names are in the INF, MediaCategories.
--*/

#ifndef _CSAUDIORK3X_DISPLAYTOPTABLE_H_
#define _CSAUDIORK3X_DISPLAYTOPTABLE_H_

// {C5B3E0D1-7A52-4C0E-9B1D-3E5A6F20A701}: "HDMI"
static const GUID CSAUDIO_NAME_HDMI =
{ 0xc5b3e0d1, 0x7a52, 0x4c0e, { 0x9b, 0x1d, 0x3e, 0x5a, 0x6f, 0x20, 0xa7, 0x01 } };
// {C5B3E0D1-7A52-4C0E-9B1D-3E5A6F20A702}: "USB-C monitor"
static const GUID CSAUDIO_NAME_DP =
{ 0xc5b3e0d1, 0x7a52, 0x4c0e, { 0x9b, 0x1d, 0x3e, 0x5a, 0x6f, 0x20, 0xa7, 0x02 } };

static
PCPIN_DESCRIPTOR HdmiNamedTopoMiniportPins[] =
{
    // KSPIN_TOPO_WAVEOUT_SOURCE
    {
      0, 0, 0,                                            // Instances
      NULL,                                               // AutomationTable
      { 0, NULL, 0, NULL,                                 // Interfaces, Mediums
        SIZEOF_ARRAY(HdmiTopoPinDataRangePointersBridge), HdmiTopoPinDataRangePointersBridge,
        KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_NONE,
        &KSCATEGORY_AUDIO, NULL, 0 }
    },
    // KSPIN_TOPO_LINEOUT_DEST
    {
      0, 0, 0,                                            // Instances
      NULL,                                               // AutomationTable
      { 0, NULL, 0, NULL,                                 // Interfaces, Mediums
        SIZEOF_ARRAY(HdmiTopoPinDataRangePointersBridge), HdmiTopoPinDataRangePointersBridge,
        KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE,
        &KSNODETYPE_HDMI_INTERFACE, &CSAUDIO_NAME_HDMI, 0 }
    }
};

static
PCFILTER_DESCRIPTOR HdmiNamedTopoMiniportFilterDescriptor =
{
  0,                                            // Version
  &AutomationHdmiJackTopoFilter,                // presence from the display driver
  sizeof(PCPIN_DESCRIPTOR), SIZEOF_ARRAY(HdmiNamedTopoMiniportPins), HdmiNamedTopoMiniportPins,
  sizeof(PCNODE_DESCRIPTOR), 0, NULL,           // Nodes
  SIZEOF_ARRAY(HdmiTopoMiniportConnections), HdmiTopoMiniportConnections,
  0, NULL                                       // Categories
};

static
PCPIN_DESCRIPTOR DpNamedTopoMiniportPins[] =
{
    // KSPIN_TOPO_WAVEOUT_SOURCE
    {
      0, 0, 0,                                            // Instances
      NULL,                                               // AutomationTable
      { 0, NULL, 0, NULL,                                 // Interfaces, Mediums
        SIZEOF_ARRAY(HdmiTopoPinDataRangePointersBridge), HdmiTopoPinDataRangePointersBridge,
        KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_NONE,
        &KSCATEGORY_AUDIO, NULL, 0 }
    },
    // KSPIN_TOPO_LINEOUT_DEST
    {
      0, 0, 0,                                            // Instances
      NULL,                                               // AutomationTable
      { 0, NULL, 0, NULL,                                 // Interfaces, Mediums
        SIZEOF_ARRAY(HdmiTopoPinDataRangePointersBridge), HdmiTopoPinDataRangePointersBridge,
        KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE,
        &KSNODETYPE_HDMI_INTERFACE, &CSAUDIO_NAME_DP, 0 }
    }
};

static
PCFILTER_DESCRIPTOR DpNamedTopoMiniportFilterDescriptor =
{
  0,                                            // Version
  &AutomationHdmiJackTopoFilter,                // presence from the display driver
  sizeof(PCPIN_DESCRIPTOR), SIZEOF_ARRAY(DpNamedTopoMiniportPins), DpNamedTopoMiniportPins,
  sizeof(PCNODE_DESCRIPTOR), 0, NULL,           // Nodes
  SIZEOF_ARRAY(HdmiTopoMiniportConnections), HdmiTopoMiniportConnections,
  0, NULL                                       // Categories
};

#endif // _CSAUDIORK3X_DISPLAYTOPTABLE_H_
