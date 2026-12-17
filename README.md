Alright.

This is my port of Undertale and Deltarune to leapfrogs.
Please enjoy.



INSTRUCTIONS: Find a retroleap tutorial on youtube

I recommend this one https://www.youtube.com/watch?v=YMP8tvbW3gI

And the official instructions
https://github.com/mac2612/retroleap


BUT, instead of using their lf2000 tar.gz and uimage, you use mine in the releases tab.
Replace their files with mine after extracting them, so you can use the included flasher.

THEN, you just do the same thing you would for Roms, but put everything in your selected game folder (where your data.win is) into /roms/butterscotch.
(YOU CAN ALSO PUT CUSTOM SAVE FILES IN THERE)

Then you select butterscotch, and the game will start preprocessing internally, which can take anywhere from 5-20 minutes depending on the game (sorry but this was the easiest way, just let it do it's thing)

You can only have ONE GAME at a time. There may be room for more, but I have it limited.
If you would like to erase the directory to clear it, you can reflash the image and format the whole roms partition, OR run ssh -i ~/sshflash/keys/id_rsa root@169.254.6.1 'rm -rf /roms/butterscotch' on your connected setup.

*Leappad2 is still currently untested due to not owning one.




Compatibility:

Undertale: Runs great almost all of the time
One room in snowdin, a couple rooms in hotland, and the omega flowey fight run badly (but still playable and very beatable)
Some other fights/areas may run slightly under full speed.

Deltarune Chapter 1: Play your heart out.

Deltarune Chapter 2: May experience lag in various areas, but should be completely beatable.

Deltarune Chapter 3: Video playback works, but it's recommended to use the ffmpeg video preprocessor in releases. Breaks after the first enemy encounter, and runs slightly below full speed.

Deltarune Chapter 4: Not enough testing to know for sure.

Deltarune Chapter 5: Starts, but generally breaks very fast. Some save files may run potentially, but this is untested.

Pizza tower 2019 demo: Works just fine aside from slowdown. Sometimes the layers get mixed up a little.

AM2R and Sonic.exe: Currently untested, but should work

Other: May work, but don't expect full compatibility. If you want to test quicker, try a build of butterscotch from 4 months ago and see if it works there first.




Have Fun!
