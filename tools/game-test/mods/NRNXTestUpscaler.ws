exec function NRNX_TestBridgeUpscaler(requestId : string)
{
	LogChannel( 'NRNXTestBridge', "NRNX|" + requestId + "|upscaler|"
		+ theGame.GetDLSSEnabled() + "|" + theGame.GetFSREnabled() + "|" + theGame.GetXESSEnabled()
		+ "|" + theGame.GetTAAEnabled() + "|" + theGame.GetDLSSRREnabled()
		+ "|" + theGame.GetDLSSGEnabled() + "|" + theGame.GetFSRFramegenEnabled() + "|" + theGame.GetXESSFGEnabled()
		+ "|" + theGame.GetPTEnabled() + "|" + theGame.GetRTEnabled()
		+ "|" + theGame.GetInGameConfigWrapper().GetVarValue('Graphics', 'AAMode') + "|" + theGame.GetFSRVersion() );
}
