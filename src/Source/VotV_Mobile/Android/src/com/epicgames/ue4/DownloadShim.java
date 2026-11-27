package com.epicgames.ue4;

import android.app.Activity;
import com.votv.probe.DownloaderActivity;
import com.votv.probe.OBBDownloaderService;
import com.votv.probe.VotVPhoneSetupActivity;

public class DownloadShim
{
	public static OBBDownloaderService DownloaderService;
	public static DownloaderActivity DownloadActivity;

	public static Class<VotVPhoneSetupActivity> GetDownloaderType()
	{
		return VotVPhoneSetupActivity.class;
	}

	public static boolean expansionFilesDelivered(Activity activity, int version)
	{
		return VotVPhoneSetupActivity.areAllRequiredFilesPresent(activity);
	}
}
