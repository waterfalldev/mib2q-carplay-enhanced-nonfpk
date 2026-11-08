# CarPlay telephony and contacts

CarPlay supplies call lists. The MMI sends vehicle data to the phone.
Audi supplies the cluster directory.

## The gate

`GatedPhoneService` follows stock's AppleLink verdict (mobile connection type 5).
While CarPlay owns the telephone tab it presents HFP type 3 and supplies CarPlay
calls, recents, favourites, battery, network information and supported actions.
Stock updates for gated functions are retained and replayed after release.

The CarPlay presentation holds back the departed Bluetooth phone's SIM-lock state.
The car modem supplies the packet data type. Incoming calls, dialing, active and
held calls retain the stock BAP contracts and completion responses.

## Calls and lists

| Path | Owner |
| --- | --- |
| Call state | stock DSICarplay callback → GatedPhoneService |
| Recents/favourites and communications | iAP2 hook → CarplayBus → telephone adapter |
| Accept/hangup/hold/swap/mute | GatedPhoneListener → iAP2 commands |
| Dial | CarPlay call-number path |
| Directory contacts | Audi address-book service, separate from iAP2 lists |

On each connection, the first complete list of recent calls establishes which
calls are already in the phone's history. Only later missed calls should trigger
the cluster indicator.

## Directory

CarPlay supplies recents and favourites. The full contact list depends on Audi's
address book and can be empty during CarPlay even when recent calls appear.
